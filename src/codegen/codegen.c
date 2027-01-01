/*
 * codegen.c - shared code-generation helpers used by both backends.
 *
 * This module holds:
 *   - emit() / new_label() / platform_symbol()  (output & label helpers)
 *   - find_local() / add_local()                (per-function symbol table)
 *   - find_function()                           (function signature lookup)
 *   - is_comparison_op(), infer_type(), ...     (lightweight type inference)
 *   - scan_locals()                             (reserve stack slots for locals)
 *   - prepare_frame()                           (compute frame size per function)
 *
 * Part of the Drift compiler, split out of the original monolithic drift.c.
 * See drift.h for the shared declarations.
 *
 * --- Changes for while/for loops ---
 *
 * scan_locals() now descends into NODE_WHILE and NODE_FOR bodies so that
 * variables declared inside loops get stack slots. For NODE_FOR it also
 * visits the initializer (the loop counter declaration).
 */

#include "../core/drift.h"
#include <string.h>

/* ================================================================
 * GLOBAL STATE (definitions)
 * ================================================================ */

int next_label_id; /* used to make unique .L0, .L1, ... labels */
DriftOS target_os = DRIFT_OS_LINUX;
Target target_arch = TARGET_X86_64;
DriftObjectFormat target_object_format = DRIFT_FORMAT_ELF;
int target_is_macos; /* changes whether symbols get a "_" prefix */
int target_is_windows;
int target_is_elf = 1;
FILE *output; /* where generated assembly is written */

const char *source_path;	 /* used in diagnostics */
void (*fatal_cleanup)(void); /* optional temp-file cleanup on error */

struct ASTNode *program_root; /* the whole parsed program */

ImportedFunction imported_functions[MAX_IMPORTED_FUNCTIONS];
int imported_function_count = 0;

Local *locals;		/* dynamically allocated array */
int local_count;	/* how many locals are currently registered */
int local_capacity; /* current capacity of the locals array */
int frame_size;		/* bytes needed for locals, before alignment */

/* Deferred cleanup blocks collected during code generation.
 * When a defer { ... } statement is encountered, its body block
 * is stored here. Before each return and at the end of the
 * function, all deferred blocks are emitted in LIFO order. */
#define MAX_DEFERS 64
struct ASTNode *defer_blocks[MAX_DEFERS];
int defer_count;

void defer_add(struct ASTNode *body) {
    if (defer_count >= MAX_DEFERS) {
        error("too many defer statements");
    }
    defer_blocks[defer_count++] = body;
}

int defer_count_get(void) {
    return defer_count;
}

struct ASTNode *defer_get(int index) {
    return defer_blocks[index];
}

void defer_clear(void) {
    defer_count = 0;
}

/* Grow the locals array when it fills up. */
static void grow_locals(void) {
	int new_cap = local_capacity ? local_capacity * 2 : INITIAL_LOCAL_CAPACITY;
	Local *grown = (Local *)realloc(locals, (size_t)new_cap * sizeof(Local));
	if (!grown) {
		error("out of memory");
	}
	locals = grown;
	local_capacity = new_cap;
}

/* ================================================================
 * OUTPUT AND LABEL HELPERS
 * ================================================================ */

/*
 * Print one line of assembly. The variadic arguments are forwarded to
 * vfprintf, which is why vfprintf is needed here.
 */
void emit(const char *format, ...) {
	va_list arguments;
	va_start(arguments, format);
	vfprintf(output, format, arguments);
	va_end(arguments);
	fputc('\n', output);
}

int new_label(void) {
	return next_label_id++;
}

/* macOS expects an underscore in front of C symbol names. */
const char *platform_symbol(const char *name) {
	static char buffer[128];
	if (!target_is_macos) {
		return name;
	}
	snprintf(buffer, sizeof(buffer), "_%s", name);
	return buffer;
}

/*
 * Read-only data lives in different sections depending on the object format.
 * Keeping this here avoids sprinkling platform tests through both backends.
 */
void emit_readonly_data_section(void) {
	switch (target_object_format) {
	case DRIFT_FORMAT_MACHO:
		emit("    .section __TEXT,__const");
		break;
	case DRIFT_FORMAT_COFF:
		emit("    .section .rdata,\"dr\"");
		break;
	case DRIFT_FORMAT_ELF:
	default:
		emit("    .section .rodata");
		break;
	}
}

/* The GNU-stack note is meaningful only in ELF object files. */
void emit_elf_notes(void) {
	if (target_object_format == DRIFT_FORMAT_ELF) {
		emit("");
		emit("    .section .note.GNU-stack,\"\",@progbits");
	}
}

/* ================================================================
 * SYMBOL TABLE
 * ================================================================ */

/*
 * Look up a variable name in the current function's symbol table. Returns
 * the whole entry (its type and stack offset), or NULL.
 */
struct Local *find_local(const char *name) {
	int i;
	for (i = 0; i < local_count; i++) {
		if (strcmp(locals[i].name, name) == 0) {
			return &locals[i];
		}
	}
	return NULL;
}

/*
 * Give a local variable the next slot on the stack and return its entry.
 * i32, i16 and char each use a 4-byte slot; f64 uses an 8-byte slot aligned
 * to 8 bytes. The total frame is aligned to 16 bytes later.
 */
struct Local *add_local(const char *name, Type type) {
	return add_local_desc(name, type, 0, 0, 0, 0);
}

struct Local *add_local_desc(const char *name, Type type, int pointer_depth,
                             int is_heap, int struct_index, int array_length) {
	int size;
	int element_size = 0;

	if (array_length > 0) {
		element_size = type_element_size(type, pointer_depth, struct_index);
		size = array_length * element_size;
		if (size > MAX_ARRAY_BYTES) {
			error("array '%s' exceeds maximum size of %d bytes",
			      name, MAX_ARRAY_BYTES);
		}
	} else if (pointer_depth > 0) {
		size = 8;
	} else if (type == TYPE_STRUCT) {
		if (struct_index < 0 || struct_index >= MAX_STRUCTS) {
			error("invalid struct index for local '%s'", name);
		}
		size = struct_defs[struct_index].total_size;
		if (size == 0) {
			error("struct '%s' has zero size", struct_defs[struct_index].name);
		}
	} else {
		size = type_size(type);
	}

	if (local_count >= local_capacity) {
		grow_locals();
	}

	/* Align array bases to 8 bytes so every element type is suitably placed. */
	if (array_length > 0) {
		frame_size = (frame_size + 7) & ~7;
	} else {
		frame_size = (frame_size + size - 1) & ~(size - 1);
	}
	frame_size += size;
	strcpy(locals[local_count].name, name);
	locals[local_count].type = type;
	locals[local_count].pointer_depth = pointer_depth;
	locals[local_count].is_heap = is_heap;
	locals[local_count].struct_index = struct_index;
	locals[local_count].array_length = array_length;
	locals[local_count].element_size = element_size;
	locals[local_count].offset = frame_size;
	local_count++;
	return &locals[local_count - 1];
}

/*
 * Resolve a subscript expression against the local symbol table. Reports a
 * compile-time diagnostic for undefined/non-array bases and for constant
 * indices outside [0, array_length). Sets *const_index_out to the constant
 * index, or -1 when the index is only known at runtime.
 */
struct Local *resolve_array_index(const char *name, struct ASTNode *index,
                                  int line, int *const_index_out) {
	struct Local *local = find_local(name);
	int value;

	if (!local) {
		error_at(line, "undefined variable '%s'", name);
	}
	if (local->array_length <= 0) {
		error_at(line, "variable '%s' is not an array", name);
	}

	if (index && eval_int_const_expr(index, &value)) {
		if (value < 0 || value >= local->array_length) {
			error_at(line,
			         "array index %d out of bounds for '%s' of length %d",
			         value, name, local->array_length);
		}
		*const_index_out = value;
	}
	else {
		*const_index_out = -1;
	}
	return local;
}

/*
 * Mangle a qualified name for use as a symbol: replace '.' with '_'.
 * Returns the length of the mangled name.
 */
int mangle_symbol(const char *input, char *output, size_t output_size) {
	size_t i;
	for (i = 0; i < output_size - 1 && input[i] != '\0'; i++) {
		output[i] = (input[i] == '.') ? '_' : input[i];
	}
	output[i] = '\0';
	return (int)i;
}

/* Find a function declaration so its signature can be used at call sites. */
struct ASTNode *find_function(const char *name) {
	int i;
	char bare[MAX_NAME];
	const char *dot;

	if (!program_root) {
		return NULL;
	}

	/* Try the full name first. */
	for (i = 0; i < program_root->program.function_count; i++) {
		struct ASTNode *function = program_root->program.functions[i];
		if (function->type == NODE_FUNCTION &&
			strcmp(function->function.name, name) == 0) {
			return function;
		}
	}

	/* If the name contains a '.', try the bare name after the dot. */
	dot = strchr(name, '.');
	if (dot) {
		strcpy(bare, dot + 1);
		for (i = 0; i < program_root->program.function_count; i++) {
			struct ASTNode *function = program_root->program.functions[i];
			if (function->type == NODE_FUNCTION &&
				strcmp(function->function.name, bare) == 0) {
				return function;
			}
		}
	}
	return NULL;
}

ImportedFunction *find_imported_function(const char *name) {
	int i;
	for (i = 0; i < imported_function_count; i++) {
		if (strcmp(imported_functions[i].name, name) == 0) {
			return &imported_functions[i];
		}
	}
	return NULL;
}

int find_function_signature(const char *name, FunctionSignature *out) {
	struct ASTNode *function;
	ImportedFunction *imported;
	int i;

	if (!out) {
		return 0;
	}
	memset(out, 0, sizeof(*out));

	imported = find_imported_function(name);
	if (imported) {
		out->return_type = imported->return_type;
		out->parameter_count = imported->parameter_count;
		for (i = 0; i < imported->parameter_count &&
			i < MAX_IMPORTED_PARAMS; i++) {
			out->parameter_types[i] = imported->parameter_types[i];
		}
		return 1;
	}

	function = find_function(name);
	if (!function) {
		return 0;
	}
	out->return_type = function->function.return_type;
	out->return_is_heap = function->function.return_is_heap;
	out->return_pointer_depth = function->function.return_pointer_depth;
	out->parameter_count = function->function.parameter_count;
	for (i = 0; i < function->function.parameter_count &&
		i < MAX_IMPORTED_PARAMS; i++) {
		out->parameter_types[i] = function->function.parameter_types[i];
	}
	return 1;
}

/* ================================================================
 * LIGHTWEIGHT TYPE INFERENCE
 * ================================================================ */

int is_comparison_op(DriftTokenType op) {
	return op == TOK_LT || op == TOK_GT || op == TOK_EQ || op == TOK_NEQ;
}

/*
 * Work out whether an expression produces a floating-point value. There is
 * no full type checker here; this handles literals, locals, calls and the
 * arithmetic/comparison combinations the backends need.
 */
Type infer_type(struct ASTNode *node) {
	struct Local *local;
	FunctionSignature signature;

	switch (node->type) {
	case NODE_FNUMBER:
		return node->float_number.is_f32 ? TYPE_F32 : TYPE_F64;
	case NODE_NUMBER:
		return TYPE_I32;
	case NODE_STRING:
		return TYPE_STR;
	case NODE_IDENTIFIER:
		local = find_local(node->identifier.name);
		return local ? local->type : TYPE_I32;
	case NODE_NAMESPACE_ACCESS: {
		char qualified[MAX_NAME * 2];
		snprintf(qualified, sizeof(qualified), "%s.%s",
			node->namespace_access.namespace, node->namespace_access.name);
		if (find_function_signature(qualified, &signature)) {
			return signature.return_type;
		}
		/* A qualified identifier resolves to the bare name's type. */
		if (find_function_signature(node->namespace_access.name, &signature)) {
			return signature.return_type;
		}
		return TYPE_I32;
	}
	case NODE_CALL: {
		/* move() returns the same type as its argument */
		if (strcmp(node->call.name, "move") == 0 && node->call.argument_count == 1) {
			return infer_type(node->call.arguments[0]);
		}
		if (find_function_signature(node->call.name, &signature)) {
			return signature.return_type;
		}
		return TYPE_I32;
	}
	case NODE_BINARY:
		if (is_comparison_op(node->binary.op)) {
			return TYPE_I32;
		}
		return binary_operand_type(node);
	case NODE_ADDR:
		/* address yields a pointer; represented as 8-byte value */
		return TYPE_STR; /* reuse 8-byte slot/type in codegen paths */
	case NODE_DEREF: {
		/* best effort: if deref of identifier pointer, return base type */
		if (node->unary.operand && node->unary.operand->type == NODE_IDENTIFIER) {
			local = find_local(node->unary.operand->identifier.name);
			if (local && local->pointer_depth > 0) {
				return local->type;
			}
		}
		return TYPE_I32;
	}
	case NODE_INDEX: {
		if (node->index.base &&
		    node->index.base->type == NODE_IDENTIFIER) {
			local = find_local(node->index.base->identifier.name);
			if (local) {
				return local->type;
			}
		}
		return TYPE_I32;
	}
	case NODE_STRUCT_ACCESS: {
		/* Resolve the field type from the object's struct definition. */
		if (node->struct_access.object &&
		    node->struct_access.object->type == NODE_IDENTIFIER) {
			local = find_local(node->struct_access.object->identifier.name);
			if (local && local->type == TYPE_STRUCT &&
			    local->pointer_depth == 0 && local->struct_index >= 0) {
				int si = local->struct_index;
				int fi;
				for (fi = 0; fi < struct_defs[si].field_count; fi++) {
					if (strcmp(struct_defs[si].fields[fi].name,
                               node->struct_access.field) == 0) {
						return struct_defs[si].fields[fi].type;
					}
				}
			}
		}
		return TYPE_I32;
	}
	default:
		return TYPE_I32;
	}
}

/*
 * Usual arithmetic conversions: f64 wins over f32, and f32 wins over any
 * integer type; i64 wins over i32. This keeps `f32 + f32` single precision
 * while promoting `f32 + f64` (or `f32 + 1.5`) to double, and `i32 + i64`
 * to 64-bit integer arithmetic.
 */
Type binary_operand_type(struct ASTNode *node) {
	Type left = infer_type(node->binary.left);
	Type right = infer_type(node->binary.right);

	/* C enums have integer (int) arithmetic semantics. */
	if (left == TYPE_ENUM) {
		left = TYPE_I32;
	}
	if (right == TYPE_ENUM) {
		right = TYPE_I32;
	}

	if (left == TYPE_F64 || right == TYPE_F64) {
		return TYPE_F64;
	}
	if (left == TYPE_F32 || right == TYPE_F32) {
		return TYPE_F32;
	}
	if (left == TYPE_I64 || right == TYPE_I64) {
		return TYPE_I64;
	}
	return TYPE_I32;
}

/* The declared type of the n-th argument of a call, or i32 if unknown. */
Type call_argument_type(struct ASTNode *call, int index) {
	FunctionSignature signature;

	if (!find_function_signature(call->call.name, &signature) ||
		index >= signature.parameter_count) {
		return TYPE_I32;
	}
	return signature.parameter_types[index];
}

/* ================================================================
 * LOCAL SCANNING (frame layout)
 * ================================================================ */

/*
 * Walk a function body and count every local variable before generating any
 * code.
 *
 * This is a small tree traversal. It looks inside blocks, if/else branches,
 * while bodies, and for bodies, because those are the places a declaration
 * can appear.
 */
void scan_locals(struct ASTNode *node) {
	int i;

	if (!node) {
		return;
	}

	if (node->type == NODE_VAR_DECL) {
		add_local_desc(node->var_decl.name, node->var_decl.type, node->var_decl.pointer_depth,
					   node->var_decl.is_heap, node->var_decl.struct_index,
					   node->var_decl.array_length);
	}
	else if (node->type == NODE_IF) {
		scan_locals(node->if_statement.then_body);
		scan_locals(node->if_statement.else_body);
	}
	else if (node->type == NODE_WHILE) {
		scan_locals(node->while_statement.body);
	}
	else if (node->type == NODE_FOR) {
		scan_locals(node->for_statement.initializer);
		scan_locals(node->for_statement.body);
	}
	else if (node->type == NODE_DEFER) {
		scan_locals(node->defer_statement.body);
	}
	else if (node->type == NODE_BLOCK) {
		for (i = 0; i < node->block.count; i++) {
			scan_locals(node->block.statements[i]);
		}
	}
}

/*
 * Work out how much stack space a function needs.
 *
 * We scan the body once to reserve space for every local, then reset the
 * symbol table so the code generator can build it again in the same order.
 *
 * The stack pointer must stay 16-byte aligned, so the size is rounded up:
 * 12 bytes becomes 16, 20 bytes becomes 32, and so on.
 */
int prepare_frame(struct ASTNode *function) {
	int i;
	int aligned_size;

	if (!locals) {
		local_capacity = INITIAL_LOCAL_CAPACITY;
		locals = (Local *)allocate((size_t)local_capacity * sizeof(Local));
	}

	local_count = 0;
	frame_size = 0;

	for (i = 0; i < function->function.parameter_count; i++) {
		add_local_desc(function->function.parameters[i], function->function.parameter_types[i],
					   function->function.parameter_pointer_depths[i],
					   function->function.parameter_is_heap[i], 0, 0);
	}

	scan_locals(function->function.body);
	aligned_size = (frame_size + STACK_ALIGNMENT - 1) & ~(STACK_ALIGNMENT - 1);

	local_count = 0;
	frame_size = 0;

	for (i = 0; i < function->function.parameter_count; i++) {
		add_local_desc(function->function.parameters[i], function->function.parameter_types[i],
					   function->function.parameter_pointer_depths[i],
					   function->function.parameter_is_heap[i], 0, 0);
	}

	return aligned_size;
}

/* Free the locals array after a function has been fully code-generated. */
void free_locals(void) {
	free(locals);
	locals = NULL;
	local_count = 0;
	local_capacity = 0;
	frame_size = 0;
	defer_clear();
}

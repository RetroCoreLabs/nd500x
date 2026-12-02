/*
 * Unit tests for the nd500x DAP adapter (src/debugger/dap_adapter.c).
 *
 * Drives the registered command callbacks directly through a
 * transport-less DAPServer instance: fills current_command.context
 * the way libdap's protocol handlers would, invokes the callback,
 * and checks both the context results and the machine-side effects
 * (BreakpointManager entries, memory contents, registers).
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <assert.h>
#include <unistd.h>

#include "../src/machine/machine_protos.h"
#include "../src/machine/breakpoints.h"
#include "../src/cpu/cpu_protos.h"
#include "../src/cpu/nd500_mmu.h"
#include "../src/cpu/instruction_helpers.h"
#include "../src/cpu/float_exact.h"
#include "../src/debugger/debugger.h"
#include "../src/ndlib/ndlib.h"
#include "../external/libdap/libdap/include/dap_server.h"
#include "../external/libdap/libdap/include/dap_server_cmds.h"

static int g_tests_run = 0;
static int g_tests_failed = 0;

#define CHECK(cond, msg) do { \
	g_tests_run++; \
	if (!(cond)) { \
		g_tests_failed++; \
		printf("FAIL: %s (line %d): %s\n", __func__, __LINE__, msg); \
	} \
} while (0)

static Nd500Machine g_m;
static Nd500Cpu g_cpu;
static DAPServer* g_srv;

static int load_test_map(const char* content, char* path, size_t path_size);

static int call_cb(DAPCommandType cmd) {
	DAPCommandCallback cb = g_srv->command_callbacks[cmd];
	if (!cb) return -1000;
	g_srv->current_command.type = cmd;
	return cb(g_srv);
}

/* -- Instruction breakpoints ------------------------------------- */

static void test_instruction_breakpoints(void) {
	InstructionBreakpointCommandContext* ctx =
		&g_srv->current_command.context.instruction_breakpoint;

	/* Pre-existing CLI breakpoint must survive DAP replace-all */
	int cli_id = bp_add(g_m.bp_mgr, 0x00001111, false);
	CHECK(cli_id >= 0, "CLI breakpoint added");
	int base_count = g_m.bp_mgr->bp_count;

	uint32_t addrs[2] = { 0x08023E9C, 0x08001000 };
	int offsets[2] = { 0, 0 };
	DAPBreakpoint results[2];
	memset(results, 0, sizeof(results));
	memset(ctx, 0, sizeof(*ctx));
	ctx->breakpoint_count = 2;
	ctx->addresses = addrs;
	ctx->offsets = offsets;
	ctx->breakpoints = results;

	CHECK(call_cb(DAP_CMD_SET_INSTRUCTION_BREAKPOINTS) == 0, "set 2 instr bps");
	CHECK(results[0].verified && results[1].verified, "both verified");
	CHECK(g_m.bp_mgr->bp_count == base_count + 2, "two bps added to manager");
	CHECK(bp_should_break_at(g_m.bp_mgr, 0x08023E9C, &g_cpu), "bp active at 0x08023E9C");

	/* Replace with one different breakpoint: old DAP bps removed,
	 * CLI bp untouched */
	uint32_t addrs2[1] = { 0x08002000 };
	int offsets2[1] = { 0 };
	DAPBreakpoint results2[1];
	memset(results2, 0, sizeof(results2));
	memset(ctx, 0, sizeof(*ctx));
	ctx->breakpoint_count = 1;
	ctx->addresses = addrs2;
	ctx->offsets = offsets2;
	ctx->breakpoints = results2;

	CHECK(call_cb(DAP_CMD_SET_INSTRUCTION_BREAKPOINTS) == 0, "replace instr bps");
	CHECK(g_m.bp_mgr->bp_count == base_count + 1, "replace-all removed old DAP bps");
	CHECK(!bp_should_break_at(g_m.bp_mgr, 0x08023E9C, &g_cpu), "old DAP bp gone");
	CHECK(bp_should_break_at(g_m.bp_mgr, 0x08002000, &g_cpu), "new DAP bp active");
	CHECK(bp_should_break_at(g_m.bp_mgr, 0x00001111, &g_cpu), "CLI bp untouched");

	/* Empty request clears all DAP instruction breakpoints */
	memset(ctx, 0, sizeof(*ctx));
	ctx->breakpoint_count = 0;
	CHECK(call_cb(DAP_CMD_SET_INSTRUCTION_BREAKPOINTS) == 0, "clear instr bps");
	CHECK(g_m.bp_mgr->bp_count == base_count, "only CLI bp remains");

	free(results[0].message);
	free(results[1].message);
	free(results2[0].message);
	bp_delete(g_m.bp_mgr, 0); /* remove CLI bp again */
}

/* A breakpoint condition decides the stop: the breakpoint stops only when
 * the condition holds, and a condition that cannot be evaluated is answered
 * as not verified instead of being set as a plain breakpoint. */
static void test_conditional_breakpoints(void) {
	InstructionBreakpointCommandContext* ctx =
		&g_srv->current_command.context.instruction_breakpoint;
	int base_count = g_m.bp_mgr->bp_count;

	uint32_t addrs[3] = { 0x08003000, 0x08003010, 0x08003020 };
	int offsets[3] = { 0, 0, 0 };
	char c0[] = "I1 == 5";
	char c1[] = "NOSUCHREG == 1";
	char c2[] = "I1 ==";
	char* conds[3] = { c0, c1, c2 };
	DAPBreakpoint results[3];
	memset(results, 0, sizeof(results));
	memset(ctx, 0, sizeof(*ctx));
	ctx->breakpoint_count = 3;
	ctx->addresses = addrs;
	ctx->offsets = offsets;
	ctx->conditions = conds;
	ctx->breakpoints = results;

	CHECK(call_cb(DAP_CMD_SET_INSTRUCTION_BREAKPOINTS) == 0, "set conditional instr bps");
	CHECK(results[0].verified, "I1 == 5 verified");
	CHECK(!results[1].verified && results[1].message != NULL, "unknown register not verified");
	CHECK(!results[2].verified && results[2].message != NULL, "missing value not verified");
	CHECK(g_m.bp_mgr->bp_count == base_count + 1, "only the good condition set");

	g_cpu.I[0] = 4;
	CHECK(!bp_should_break_at(g_m.bp_mgr, 0x08003000, &g_cpu), "no stop while I1 != 5");
	g_cpu.I[0] = 5;
	CHECK(bp_should_break_at(g_m.bp_mgr, 0x08003000, &g_cpu), "stop when I1 == 5");
	CHECK(!bp_should_break_at(g_m.bp_mgr, 0x08003010, &g_cpu), "rejected bp never stops");

	/* The CLI form in the command reference quotes the condition */
	ExprResult q = bp_evaluate_condition("\"I1 >= 5\"", &g_cpu);
	CHECK(q.valid && q.value == 1, "quoted condition evaluates");
	q = bp_evaluate_condition("I1 < 05", &g_cpu);
	CHECK(q.valid && q.value == 0, "leading-0 number, < operator");
	q = bp_evaluate_condition("I1 == 5x", &g_cpu);
	CHECK(!q.valid, "trailing junk after the number refused");

	/* Source breakpoint with a condition (condition carried in the
	 * DAPBreakpoint itself) */
	char path[96];
	CHECK(load_test_map("COND.PLNC:3 -> 0x08003100\n", path, sizeof(path)) == 0, "map loaded");
	BreakpointCommandContext* sctx = &g_srv->current_command.context.breakpoint;
	DAPBreakpoint sbp[1];
	memset(sbp, 0, sizeof(sbp));
	sbp[0].line = 3;
	char scond[] = "I2 != 0x10";
	sbp[0].condition = scond;
	memset(sctx, 0, sizeof(*sctx));
	sctx->source_path = "COND.PLNC";
	sctx->breakpoints = sbp;
	sctx->breakpoint_count = 1;
	CHECK(call_cb(DAP_CMD_SET_BREAKPOINTS) == 0, "set conditional source bp");
	CHECK(sbp[0].verified, "source condition verified");
	g_cpu.I[1] = 0x10;
	CHECK(!bp_should_break_at(g_m.bp_mgr, 0x08003100, &g_cpu), "no stop while I2 == 0x10");
	g_cpu.I[1] = 0x11;
	CHECK(bp_should_break_at(g_m.bp_mgr, 0x08003100, &g_cpu), "stop when I2 != 0x10");

	/* Clear both sets */
	memset(sctx, 0, sizeof(*sctx));
	sctx->source_path = "COND.PLNC";
	CHECK(call_cb(DAP_CMD_SET_BREAKPOINTS) == 0, "clear source bps");
	memset(ctx, 0, sizeof(*ctx));
	CHECK(call_cb(DAP_CMD_SET_INSTRUCTION_BREAKPOINTS) == 0, "clear instr bps");
	CHECK(g_m.bp_mgr->bp_count == base_count, "all conditional bps removed");

	for (int i = 0; i < 3; i++) free(results[i].message);
	free(sbp[0].message);
	g_cpu.I[0] = 0;
	g_cpu.I[1] = 0;
	ndlib_symbols_clear();
	remove(path);
}

/* -- Data breakpoints (watchpoints) ------------------------------ */

static void test_data_breakpoint_info(void) {
	DataBreakpointInfoCommandContext* ctx =
		&g_srv->current_command.context.data_breakpoint_info;

	/* Plain hex address, default virtual space, default 4 bytes */
	memset(ctx, 0, sizeof(*ctx));
	ctx->name = "0x1000032C";
	ctx->as_address = true;
	CHECK(call_cb(DAP_CMD_DATA_BREAKPOINT_INFO) == 0, "info hex addr");
	CHECK(ctx->data_id != NULL, "dataId produced");
	CHECK(ctx->data_id && strcmp(ctx->data_id, "V:0x1000032C:4") == 0,
	      "dataId is V:0x1000032C:4");
	CHECK(ctx->supports_read && ctx->supports_write && ctx->supports_read_write,
	      "all access types supported");
	free((char*)ctx->data_id);
	free((char*)ctx->description);

	/* Physical prefix and explicit byte count */
	memset(ctx, 0, sizeof(*ctx));
	ctx->name = "phys:0x2000";
	ctx->as_address = true;
	ctx->bytes = 2;
	CHECK(call_cb(DAP_CMD_DATA_BREAKPOINT_INFO) == 0, "info phys addr");
	CHECK(ctx->data_id && strcmp(ctx->data_id, "P:0x00002000:2") == 0,
	      "dataId is P:0x00002000:2");
	free((char*)ctx->data_id);
	free((char*)ctx->description);

	/* Unresolvable name yields NULL dataId (not an error response) */
	memset(ctx, 0, sizeof(*ctx));
	ctx->name = "no_such_symbol_xyz";
	CHECK(call_cb(DAP_CMD_DATA_BREAKPOINT_INFO) == 0, "info bad symbol rc");
	CHECK(ctx->data_id == NULL, "bad symbol gives NULL dataId");
	free((char*)ctx->description);
}

static void test_set_data_breakpoints(void) {
	SetDataBreakpointsCommandContext* ctx =
		&g_srv->current_command.context.set_data_breakpoints;

	/* Pre-existing CLI watchpoint must survive DAP replace-all */
	int cli_wp = wp_add(g_m.bp_mgr, 0x3333, 4, WP_TYPE_READ);
	CHECK(cli_wp >= 0, "CLI watchpoint added");
	int base_count = g_m.bp_mgr->wp_count;

	/* One write watch + one readWrite watch (becomes two entries) */
	char id_w[] = "P:0x00002000:4";
	char id_rw[] = "P:0x00002100:2";
	char acc_w[] = "write";
	char acc_rw[] = "readWrite";
	char* ids[2] = { id_w, id_rw };
	char* access[2] = { acc_w, acc_rw };
	DAPBreakpoint results[2];
	memset(results, 0, sizeof(results));
	memset(ctx, 0, sizeof(*ctx));
	ctx->breakpoint_count = 2;
	ctx->data_ids = ids;
	ctx->access_types = access;
	ctx->breakpoints = results;

	CHECK(call_cb(DAP_CMD_SET_DATA_BREAKPOINTS) == 0, "set data bps");
	CHECK(results[0].verified && results[1].verified, "both verified");
	CHECK(g_m.bp_mgr->wp_count == base_count + 3,
	      "write=1 entry, readWrite=2 entries");
	CHECK(wp_should_break_on_write(g_m.bp_mgr, 0x2000, 0xAB), "write watch fires");
	CHECK(!wp_should_break_on_write(g_m.bp_mgr, 0x2004, 0xAB),
	      "write watch bounded by length");
	CHECK(wp_should_break_on_read(g_m.bp_mgr, 0x2101), "readWrite read fires");
	CHECK(wp_should_break_on_write(g_m.bp_mgr, 0x2100, 1), "readWrite write fires");

	/* Replace-all with empty set removes DAP watchpoints only */
	memset(ctx, 0, sizeof(*ctx));
	ctx->breakpoint_count = 0;
	CHECK(call_cb(DAP_CMD_SET_DATA_BREAKPOINTS) == 0, "clear data bps");
	CHECK(g_m.bp_mgr->wp_count == base_count, "only CLI wp remains");
	CHECK(wp_should_break_on_read(g_m.bp_mgr, 0x3333), "CLI wp untouched");

	free(results[0].message);
	free(results[1].message);
	wp_delete(g_m.bp_mgr, 0);
}

static void test_register_watchpoints(void) {
	DataBreakpointInfoCommandContext* ictx =
		&g_srv->current_command.context.data_breakpoint_info;
	SetDataBreakpointsCommandContext* ctx =
		&g_srv->current_command.context.set_data_breakpoints;

	/* dataBreakpointInfo on a register name yields R:<NAME> */
	memset(ictx, 0, sizeof(*ictx));
	ictx->name = "I1";
	CHECK(call_cb(DAP_CMD_DATA_BREAKPOINT_INFO) == 0, "info register");
	CHECK(ictx->data_id && strcmp(ictx->data_id, "R:I1") == 0, "dataId is R:I1");
	free((char*)ictx->data_id);
	free((char*)ictx->description);

	/* setDataBreakpoints installs a register watch primed with the
	 * current value */
	g_cpu.I[0] = 0x11111111;
	char id_i1[] = "R:I1";
	char* ids[1] = { id_i1 };
	DAPBreakpoint results[1];
	memset(results, 0, sizeof(results));
	memset(ctx, 0, sizeof(*ctx));
	ctx->breakpoint_count = 1;
	ctx->data_ids = ids;
	ctx->breakpoints = results;
	CHECK(call_cb(DAP_CMD_SET_DATA_BREAKPOINTS) == 0, "set register watch");
	CHECK(results[0].verified, "register watch verified");
	CHECK(g_m.bp_mgr->wp_count == 1, "one watchpoint installed");
	CHECK(g_m.bp_mgr->watchpoints[0].type == WP_TYPE_REGISTER, "type REGISTER");
	CHECK(g_m.bp_mgr->watchpoints[0].last_value == 0x11111111,
	      "primed with current value");

	/* wp_check_registers: no change -> no hit; change -> hit */
	uint32_t regs[WP_REG_INDEX_COUNT] = {
		g_cpu.PC, g_cpu.I[0], g_cpu.I[1], g_cpu.I[2], g_cpu.I[3],
		g_cpu.L, g_cpu.B, g_cpu.R
	};
	CHECK(wp_check_registers(g_m.bp_mgr, regs) == -1, "unchanged: no hit");
	regs[1] = 0x22222222;
	CHECK(wp_check_registers(g_m.bp_mgr, regs) == 0, "changed: watch 0 hit");
	CHECK(wp_check_registers(g_m.bp_mgr, regs) == -1, "hit consumed (last_value updated)");

	/* Register watch fires through a real CPU step: watch PC, execute
	 * one instruction (PC always changes) */
	g_m.memory[0x1000] = 0x6C;
	g_m.memory[0x1001] = 0x00;
	g_cpu.PC = 0x1000;
	char id_pc[] = "R:PC";
	char* ids2[1] = { id_pc };
	DAPBreakpoint results2[1];
	memset(results2, 0, sizeof(results2));
	memset(ctx, 0, sizeof(*ctx));
	ctx->breakpoint_count = 1;
	ctx->data_ids = ids2;
	ctx->breakpoints = results2;
	CHECK(call_cb(DAP_CMD_SET_DATA_BREAKPOINTS) == 0, "set PC watch");
	g_m.stop_reason = STOP_NONE;
	bool stepped = nd500_cpu_step(&g_cpu);
	CHECK(!stepped, "step returned false (watch hit)");
	CHECK(g_m.stop_reason == STOP_WATCHPOINT_REGISTER, "stop reason register watch");

	/* Clear DAP watches */
	memset(ctx, 0, sizeof(*ctx));
	ctx->breakpoint_count = 0;
	CHECK(call_cb(DAP_CMD_SET_DATA_BREAKPOINTS) == 0, "clear register watches");
	CHECK(g_m.bp_mgr->wp_count == 0, "all register watches removed");
	g_m.stop_reason = STOP_NONE;

	free(results[0].message);
	free(results2[0].message);
}

/* -- Memory read/write (base64) ---------------------------------- */

static void test_memory_roundtrip(void) {
	WriteMemoryCommandContext* wctx = &g_srv->current_command.context.write_memory;
	ReadMemoryCommandContext* rctx = &g_srv->current_command.context.read_memory;

	char hello_b64[] = "SEVMTE8=";
	/* "HELLO" == base64 "SEVMTE8=" */
	memset(wctx, 0, sizeof(*wctx));
	wctx->memory_reference = 0x4000;
	wctx->data = hello_b64;
	CHECK(call_cb(DAP_CMD_WRITE_MEMORY) == 0, "write memory");
	CHECK(wctx->bytes_written == 5, "5 bytes written");
	CHECK(memcmp(g_m.memory + 0x4000, "HELLO", 5) == 0, "bytes landed in memory");

	memset(rctx, 0, sizeof(*rctx));
	rctx->memory_reference = 0x4000;
	rctx->count = 5;
	CHECK(call_cb(DAP_CMD_READ_MEMORY) == 0, "read memory");
	CHECK(rctx->base64_data && strcmp(rctx->base64_data, "SEVMTE8=") == 0,
	      "read returns base64 of HELLO");
	CHECK(rctx->unreadable_bytes == 0, "all bytes readable");
	free(rctx->base64_data);

	/* Debugger memory access must not trigger watchpoints */
	int wp = wp_add(g_m.bp_mgr, 0x4000, 4, WP_TYPE_WRITE);
	CHECK(wp >= 0, "watchpoint on write set");
	g_m.run_flag = 1;
	g_m.stop_reason = STOP_NONE;
	memset(wctx, 0, sizeof(*wctx));
	wctx->memory_reference = 0x4000;
	wctx->data = hello_b64;
	CHECK(call_cb(DAP_CMD_WRITE_MEMORY) == 0, "write over watched memory");
	CHECK(g_m.stop_reason == STOP_NONE, "DAP write did not trip watchpoint");
	CHECK(g_m.run_flag == 1, "DAP write did not stop machine");
	g_m.run_flag = 0;
	wp_delete(g_m.bp_mgr, 0);

	/* Out-of-range read reports unreadable bytes */
	memset(rctx, 0, sizeof(*rctx));
	rctx->memory_reference = g_m.memory_size - 2;
	rctx->count = 8;
	CHECK(call_cb(DAP_CMD_READ_MEMORY) == 0, "read past end");
	CHECK(rctx->unreadable_bytes == 6, "6 bytes unreadable past end");
	free(rctx->base64_data);
}

/* -- Registers: scopes / variables / setVariable / evaluate ------ */

static void free_variable_results(VariablesCommandContext* ctx) {
	for (int i = 0; i < ctx->variable_count; i++) {
		free(ctx->variable_array[i].name);
		free(ctx->variable_array[i].value);
		free(ctx->variable_array[i].type);
	}
	free(ctx->variable_array);
	ctx->variable_array = NULL;
	ctx->variable_count = 0;
}

static int count_scope_vars(int ref) {
	VariablesCommandContext* vctx = &g_srv->current_command.context.variables;
	memset(vctx, 0, sizeof(*vctx));
	vctx->variables_reference = ref;
	if (call_cb(DAP_CMD_VARIABLES) != 0) return -1;
	int n = vctx->variable_count;
	free_variable_results(vctx);
	return n;
}

static void test_scopes_and_variables(void) {
	ScopesCommandContext* sctx = &g_srv->current_command.context.scopes;
	memset(sctx, 0, sizeof(*sctx));
	CHECK(call_cb(DAP_CMD_SCOPES) == 0, "scopes");
	CHECK(sctx->scope_count == 8, "eight scopes (mirrors CLI regs sections)");
	CHECK(sctx->scopes && strcmp(sctx->scopes[0].name, "Core") == 0,
	      "first scope is Core");
	int core_ref = sctx->scopes[0].variables_reference;
	int int_ref = sctx->scopes[1].variables_reference;
	int float_ref = sctx->scopes[2].variables_reference;
	int mmu_ref = 0, trap_ref = 0;
	for (int i = 0; i < sctx->scope_count; i++) {
		if (strcmp(sctx->scopes[i].name, "MMU / Domain") == 0)
			mmu_ref = sctx->scopes[i].variables_reference;
		if (strcmp(sctx->scopes[i].name, "Trap Control") == 0)
			trap_ref = sctx->scopes[i].variables_reference;
		free(sctx->scopes[i].name);
	}
	free(sctx->scopes);
	CHECK(mmu_ref != 0 && trap_ref != 0, "MMU and Trap Control scopes present");

	g_cpu.PC = 0x08023E9C;
	g_cpu.I[0] = 0xDEADBEEF;
	g_cpu.OTE1 = 0x0F01DA00;
	g_cpu.ST1 = ND500_FLAG_Z | ND500_FLAG_PIA;

	/* Core scope: PC/FLAGS/ST1/ST2 + Flags ASCII summary */
	VariablesCommandContext* vctx = &g_srv->current_command.context.variables;
	memset(vctx, 0, sizeof(*vctx));
	vctx->variables_reference = core_ref;
	CHECK(call_cb(DAP_CMD_VARIABLES) == 0, "variables (Core)");
	CHECK(vctx->variable_count == 5, "Core: 5 variables");
	int found_pc = 0, found_flags_ascii = 0;
	for (int i = 0; i < vctx->variable_count; i++) {
		if (strcmp(vctx->variable_array[i].name, "PC") == 0 &&
		    strcmp(vctx->variable_array[i].value, "1000437234B") == 0) found_pc = 1; /* 0x08023E9C */
		if (strcmp(vctx->variable_array[i].name, "Flags") == 0 &&
		    strcmp(vctx->variable_array[i].value, "PdZscko") == 0) found_flags_ascii = 1;
	}
	CHECK(found_pc, "PC listed with correct value");
	CHECK(found_flags_ascii, "Flags ASCII string correct (PdZscko)");
	free_variable_results(vctx);

	/* Integer scope: I1-I4 */
	memset(vctx, 0, sizeof(*vctx));
	vctx->variables_reference = int_ref;
	CHECK(call_cb(DAP_CMD_VARIABLES) == 0, "variables (Integer)");
	CHECK(vctx->variable_count == 4, "Integer: 4 variables");
	CHECK(strcmp(vctx->variable_array[0].name, "I1") == 0 &&
	      strcmp(vctx->variable_array[0].value, "33653337357B") == 0, /* 0xDEADBEEF */
	      "I1 listed with correct value");
	free_variable_results(vctx);

	/* Float scope: A1-4, E1-4 + computed D1-D4 */
	CHECK(count_scope_vars(float_ref) == 12, "Float: 12 variables (A,E,D)");
	/* D1 is the exact decimal of E1:A1 (a host %f gave "0.071875"); the text is the one
	 * test_float_exact.c worked out with exact rational arithmetic, and it is the text of the
	 * bits the scope's own E1 and A1 rows show */
	g_cpu.E[0] = 0x3F499999u;
	g_cpu.A[0] = 0x9999999Au;
	g_cpu.E[1] = 0x40900000u;
	g_cpu.A[1] = 0u;
	memset(vctx, 0, sizeof(*vctx));
	vctx->variables_reference = float_ref;
	CHECK(call_cb(DAP_CMD_VARIABLES) == 0, "variables (Float)");
	{
		const char *d1 = NULL, *d2 = NULL, *a1 = NULL, *e1 = NULL;
		for (int i = 0; i < vctx->variable_count; i++) {
			const char* n = vctx->variable_array[i].name;
			const char* v = vctx->variable_array[i].value;
			if (strcmp(n, "D1") == 0) d1 = v;
			if (strcmp(n, "D2") == 0) d2 = v;
			if (strcmp(n, "A1") == 0) a1 = v;
			if (strcmp(n, "E1") == 0) e1 = v;
		}
		CHECK(d1 && strcmp(d1, "0.07187500000000000138777878078144567552953...") == 0,
		      "D1 is the exact value of E1:A1");
		CHECK(d2 && strcmp(d2, "2.5") == 0, "D2 is 2.5 (E2:A2 = 40900000 00000000 hex)");
		CHECK(e1 && a1 && strtoull(e1, NULL, 8) == 0x3F499999u && strtoull(a1, NULL, 8) == 0x9999999Au,
		      "E1 and A1 rows show the bits D1 is made of (octal)");
		char want[80];
		uint64_t bits = (strtoull(e1 ? e1 : "0", NULL, 8) << 32) | strtoull(a1 ? a1 : "0", NULL, 8);
		nd500_fx_text(bits, true, want, sizeof want);
		CHECK(d1 && strcmp(d1, want) == 0, "D1 equals nd500_fx_text of the E1:A1 rows");
	}
	free_variable_results(vctx);
	memset(g_cpu.E, 0, sizeof g_cpu.E);
	memset(g_cpu.A, 0, sizeof g_cpu.A);
	/* MMU scope: CED, CAD, PS, PSTP, DITBASE */
	CHECK(count_scope_vars(mmu_ref) == 5, "MMU: 5 variables");
	/* Trap Control: OTE/CTE/MTE/TEMM pairs */
	memset(vctx, 0, sizeof(*vctx));
	vctx->variables_reference = trap_ref;
	CHECK(call_cb(DAP_CMD_VARIABLES) == 0, "variables (Trap Control)");
	CHECK(vctx->variable_count == 8, "Trap Control: 8 variables");
	CHECK(strcmp(vctx->variable_array[0].name, "OTE1") == 0 &&
	      strcmp(vctx->variable_array[0].value, "1700355000B") == 0, /* 0x0F01DA00 */
	      "OTE1 listed with correct value");
	free_variable_results(vctx);

	/* setVariable writes a register (Integer scope) */
	SetVariableCommandContext* svctx = &g_srv->current_command.context.set_variable;
	memset(svctx, 0, sizeof(*svctx));
	svctx->variables_reference = int_ref;
	svctx->name = "I2";
	svctx->value = "0x12345678";
	CHECK(call_cb(DAP_CMD_SET_VARIABLE) == 0, "setVariable I2");
	CHECK(g_cpu.I[1] == 0x12345678, "I2 register written");
	CHECK(svctx->new_value && strcmp(svctx->new_value, "2215053170B") == 0,
	      "new value echoed (octal, 0x12345678)");
	free((char*)svctx->new_value);
	free((char*)svctx->type);

	/* setVariable rejects unknown register and computed variables */
	memset(svctx, 0, sizeof(*svctx));
	svctx->variables_reference = int_ref;
	svctx->name = "NOPE";
	svctx->value = "1";
	CHECK(call_cb(DAP_CMD_SET_VARIABLE) != 0, "unknown register rejected");
	memset(svctx, 0, sizeof(*svctx));
	svctx->variables_reference = float_ref;
	svctx->name = "D1";
	svctx->value = "1";
	CHECK(call_cb(DAP_CMD_SET_VARIABLE) != 0, "computed D1 rejected");
	g_cpu.ST1 = 0;
}

/* evaluate EXPR (context repl when repl) and compare the result text */
static int eval_is(const char* expr, int repl, int hex, const char* want) {
	EvaluateCommandContext* ctx = &g_srv->current_command.context.evaluate;
	memset(ctx, 0, sizeof(*ctx));
	ctx->expression = expr;
	ctx->context = repl ? "repl" : NULL;
	ctx->format_options.hex = hex ? 1 : 0;
	int ok = call_cb(DAP_CMD_EVALUATE) == 0 && ctx->result && strcmp(ctx->result, want) == 0;
	if (!ok) printf("  evaluate %s: got %s, want %s\n", expr, ctx->result ? ctx->result : "(none)", want);
	free((char*)ctx->result);
	free((char*)ctx->type);
	return ok;
}

static int set_radix(const char* word) {
	SetRadixContext* rctx = &g_srv->current_command.context.set_radix;
	memset(rctx, 0, sizeof(*rctx));
	snprintf(rctx->radix, sizeof rctx->radix, "%s", word);
	return call_cb(DAP_CMD_SET_RADIX);
}

/* The radix (docs/debug-types.md in nd-lang): one value in octal, decimal and hex, switched by
 * setRadix and by the console command, format hex for one request, the forms setVariable reads */
static void test_radix(void) {
	g_cpu.R = 0xFFFFFFFBu;
	CHECK(eval_is("R", 0, 0, "37777777773B"), "R in octal (the default)");
	CHECK(eval_is("R", 0, 1, "0FFFFFFFBH"), "R with format hex, a 0 before a letter");
	CHECK(eval_is("R", 0, 0, "37777777773B"), "format hex was for one request only");
	CHECK(set_radix("decimal") == 0, "setRadix decimal");
	CHECK(eval_is("R", 0, 0, "4294967291"), "R in decimal (a register is unsigned)");
	CHECK(eval_is("radix", 1, 0, "radix decimal"), "console: radix reports decimal");
	CHECK(eval_is("radix hex", 1, 0, "radix hex"), "console: radix hex switches");
	CHECK(eval_is("R", 0, 0, "0FFFFFFFBH"), "R in hex");
	CHECK(eval_is("radix roman", 1, 0, "Error: radix is octal, decimal or hex, not 'roman'"),
	      "console: an unknown radix is refused");
	CHECK(eval_is("R", 0, 0, "0FFFFFFFBH"), "a refused radix keeps hex");
	CHECK(set_radix("roman") != 0, "setRadix roman refused");
	g_cpu.R = 0x12;
	CHECK(eval_is("R", 0, 0, "12H"), "a hex value that starts with a digit has no 0 before it");
	CHECK(set_radix("octal") == 0, "setRadix octal");
	CHECK(eval_is("R", 0, 0, "22B"), "R in octal, no leading zeros");
	/* the number forms evaluate reads: B octal, H hex, 0x hex, decimal */
	CHECK(eval_is("22B", 0, 0, "22B"), "literal 22B");
	CHECK(eval_is("12H", 0, 0, "22B"), "literal 12H");
	CHECK(eval_is("0x12", 0, 0, "22B"), "literal 0x12");
	CHECK(eval_is("18", 0, 0, "22B"), "literal 18");
}

static void test_evaluate(void) {
	EvaluateCommandContext* ctx = &g_srv->current_command.context.evaluate;

	g_cpu.R = 0x100002E4;
	memset(ctx, 0, sizeof(*ctx));
	ctx->expression = "R";
	CHECK(call_cb(DAP_CMD_EVALUATE) == 0, "evaluate register");
	CHECK(ctx->result && strcmp(ctx->result, "2000001344B") == 0,
	      "register value formatted (octal, 0x100002E4)");
	free((char*)ctx->result);
	free((char*)ctx->type);

	memset(ctx, 0, sizeof(*ctx));
	ctx->expression = "0x1234";
	CHECK(call_cb(DAP_CMD_EVALUATE) == 0, "evaluate literal");
	CHECK(ctx->result && strcmp(ctx->result, "11064B") == 0,
	      "literal value formatted (octal, 0x1234)");
	free((char*)ctx->result);
	free((char*)ctx->type);

	memset(ctx, 0, sizeof(*ctx));
	ctx->expression = "not(a)symbol";
	CHECK(call_cb(DAP_CMD_EVALUATE) == 0, "evaluate garbage rc");
	CHECK(ctx->type && strcmp(ctx->type, "error") == 0, "garbage yields error type");
	free((char*)ctx->result);
	free((char*)ctx->type);
}

/* -- Execution control state ------------------------------------- */

static void test_execution_control(void) {
	StepCommandContext* step = &g_srv->current_command.context.step;

	/* Step executes exactly one instruction: put a 2-byte no-crash
	 * instruction at PC. Use 0x6C 0x00 ("w1 + $0" from the test json). */
	g_m.run_flag = 0;
	g_m.stop_reason = STOP_NONE;
	g_cpu.PC = 0x1000;
	g_m.memory[0x1000] = 0x6C;
	g_m.memory[0x1001] = 0x00;
	memset(step, 0, sizeof(*step));
	step->thread_id = 1;
	step->granularity = DAP_STEP_GRANULARITY_INSTRUCTION;
	CHECK(call_cb(DAP_CMD_NEXT) == 0, "step (next)");
	CHECK(g_cpu.PC == 0x1002, "PC advanced by one instruction");

	/* Stepping off a breakpoint the CPU is parked on must execute the
	 * instruction, not immediately re-break (resume-skip logic) */
	g_cpu.PC = 0x1000;
	int bp = bp_add(g_m.bp_mgr, 0x1000, false);
	CHECK(bp >= 0, "bp at parked PC set");
	g_m.stop_reason = STOP_BREAKPOINT; /* as if we just stopped here */
	memset(step, 0, sizeof(*step));
	step->thread_id = 1;
	g_m.stop_reason = STOP_NONE;
	CHECK(call_cb(DAP_CMD_NEXT) == 0, "step off breakpoint");
	CHECK(g_cpu.PC == 0x1002, "stepped past parked breakpoint");
	CHECK(g_m.stop_reason == STOP_NONE, "no spurious breakpoint stop");
	bp_delete(g_m.bp_mgr, bp);

	/* Step while running is rejected */
	g_m.run_flag = 1;
	CHECK(call_cb(DAP_CMD_NEXT) != 0, "step while running rejected");
	g_m.run_flag = 0;

	/* Pause stops the machine */
	g_m.run_flag = 1;
	CHECK(call_cb(DAP_CMD_PAUSE) == 0, "pause");
	CHECK(g_m.run_flag == 0, "pause cleared run flag");

	/* configurationDone bookkeeping */
	g_srv->debugger_state.configuration_done = false;
	CHECK(call_cb(DAP_CMD_CONFIGURATION_DONE) == 0, "configurationDone");
	CHECK(g_srv->debugger_state.configuration_done, "flag set");
}

/* -- Stack trace ------------------------------------------------- */

static void test_stack_trace(void) {
	StackTraceCommandContext* ctx = &g_srv->current_command.context.stack_trace;
	g_cpu.PC = 0x08023E9C;
	memset(ctx, 0, sizeof(*ctx));
	ctx->levels = 10;
	CHECK(call_cb(DAP_CMD_STACK_TRACE) == 0, "stackTrace");
	CHECK(ctx->frame_count == 1, "one frame");
	CHECK(ctx->frames && ctx->frames[0].instruction_pointer_reference == (int)0x08023E9C,
	      "frame IP is PC");
	CHECK(ctx->frames && ctx->frames[0].name != NULL, "frame has a name");
	if (ctx->frames) {
		free(ctx->frames[0].name);
		free(ctx->frames[0].source_path);
		free(ctx->frames[0].source_name);
		free(ctx->frames);
	}
}

/* Write a source-line map file and load it. Returns 0 on success. */
static int load_test_map(const char* content, char* path, size_t path_size) {
	snprintf(path, path_size, "/tmp/test_dap_adapter_%d.map", (int)getpid());
	FILE* f = fopen(path, "w");
	if (!f) return -1;
	fputs(content, f);
	fclose(f);
	ndlib_symbols_clear();
	return ndlib_map_load(path);
}

/* Run stackTrace at pc and copy out the frame's source name and line.
 * name_out is "" when the frame has no source. */
static void stack_trace_source_at(uint32_t pc, char* name_out, size_t name_size, int* line_out) {
	StackTraceCommandContext* ctx = &g_srv->current_command.context.stack_trace;
	g_cpu.PC = pc;
	memset(ctx, 0, sizeof(*ctx));
	ctx->levels = 10;
	name_out[0] = '\0';
	*line_out = 0;
	if (call_cb(DAP_CMD_STACK_TRACE) != 0 || !ctx->frames) return;
	if (ctx->frames[0].source_name) {
		snprintf(name_out, name_size, "%s", ctx->frames[0].source_name);
	}
	*line_out = ctx->frames[0].line;
	free(ctx->frames[0].name);
	free(ctx->frames[0].source_path);
	free(ctx->frames[0].source_name);
	free(ctx->frames);
	ctx->frames = NULL;
}

/* A frame whose PC has a source line in the map carries that file and line. */
static void test_stack_trace_source_line(void) {
	char path[96];
	char name[64];
	int line = 0;
	CHECK(load_test_map("prog.c:12 -> 0x08023E9C\n", path, sizeof(path)) == 0, "map loaded");
	stack_trace_source_at(0x08023E9C, name, sizeof(name), &line);
	CHECK(strcmp(name, "prog.c") == 0, "frame source is prog.c");
	CHECK(line == 12, "frame line is 12");
	ndlib_symbols_clear();
	remove(path);
}

/* A PLANC source is shown, and a PC inside a line (not its first word)
 * finds the line whose address range holds it. */
static void test_stack_trace_planc_line_range(void) {
	char path[96];
	char name[64];
	int line = 0;
	CHECK(load_test_map("PROG.PLNC:7 -> 0x08001000\n"
	                    "PROG.PLNC:8 -> 0x08001006\n"
	                    "PROG.PLNC:9 -> 0x08001010\n", path, sizeof(path)) == 0, "map loaded");

	stack_trace_source_at(0x08001000, name, sizeof(name), &line);
	CHECK(strcmp(name, "PROG.PLNC") == 0, "PLANC source shown at first word of line 7");
	CHECK(line == 7, "line 7 at its first word");

	stack_trace_source_at(0x08001004, name, sizeof(name), &line);
	CHECK(strcmp(name, "PROG.PLNC") == 0, "PLANC source shown inside line 7");
	CHECK(line == 7, "PC inside line 7 finds line 7");

	stack_trace_source_at(0x08001006, name, sizeof(name), &line);
	CHECK(line == 8, "first word of line 8 finds line 8");

	stack_trace_source_at(0x0800100E, name, sizeof(name), &line);
	CHECK(line == 8, "last word before line 9 finds line 8");

	stack_trace_source_at(0x08000FFE, name, sizeof(name), &line);
	CHECK(name[0] == '\0' && line == 0, "PC below the first line has no source");

	ndlib_symbols_clear();
	remove(path);
}

/* -- Disassemble ------------------------------------------------- */

static void test_disassemble(void) {
	DisassembleCommandContext* ctx = &g_srv->current_command.context.disassemble;

	/* Two adds back to back at 0x1000 (placed by execution test) */
	g_m.memory[0x1000] = 0x6C;
	g_m.memory[0x1001] = 0x00;
	g_m.memory[0x1002] = 0x6C;
	g_m.memory[0x1003] = 0x01;
	memset(ctx, 0, sizeof(*ctx));
	ctx->memory_reference = 0x1000;
	ctx->instruction_count = 2;
	CHECK(call_cb(DAP_CMD_DISASSEMBLE) == 0, "disassemble");
	CHECK(ctx->actual_instruction_count == 2, "two instructions decoded");
	CHECK(ctx->instructions && ctx->instructions[0].address &&
	      strcmp(ctx->instructions[0].address, "0x00001000") == 0,
	      "first address formatted");
	for (int i = 0; i < ctx->actual_instruction_count; i++) {
		free(ctx->instructions[i].address);
		free(ctx->instructions[i].instruction);
		free(ctx->instructions[i].symbol);
	}
	free(ctx->instructions);
}

/* -- Addresses with no page: the debugger looks, the program does not trap -------------------- */

/* Nothing a debugger asks for may change the CPU: no trap, no handler entered, no fault noted. */
#define UNCHANGED(what) do { \
	CHECK(memcmp(&before, &g_cpu, sizeof before) == 0, what ": the CPU is unchanged"); \
	CHECK(!nd500_trap_occurred() && g_m.stop_reason == STOP_NONE, what ": no trap, no stop"); \
	nd500_trap_clear(); \
	g_m.stop_reason = STOP_NONE; \
	g_cpu = before; \
} while (0)

static void test_unmapped(void) {
	ReadMemoryCommandContext* rctx = &g_srv->current_command.context.read_memory;
	WriteMemoryCommandContext* wctx = &g_srv->current_command.context.write_memory;
	DisassembleCommandContext* dctx = &g_srv->current_command.context.disassemble;
	SetDataBreakpointsCommandContext* bctx = &g_srv->current_command.context.set_data_breakpoints;
	char b64[] = "SEVMTE8=";

	/* Segment 1: data and program, one 2 KB page at physical 8000 hex. Segment 0: nothing. */
	nd500_mmu_set_pst_entry(&g_cpu, 5, PS_AZI, 0x8000u >> PGSHIFT);
	nd500_mmu_set_data_capability(&g_cpu, (uint8_t)g_cpu.CED, 1, DC_WRP | 5);
	nd500_mmu_set_program_capability(&g_cpu, (uint8_t)g_cpu.CED, 1, 5);
	nd500_mmu_enable(&g_cpu);
	memcpy(g_m.memory + 0x8000, "HELLO", 5);
	memcpy(g_m.memory, "ZERO", 4);
	nd500_trap_clear();
	g_m.stop_reason = STOP_NONE;
	const uint32_t seg1 = 1u << SGSHIFT;
	const Nd500Cpu before = g_cpu;

	memset(rctx, 0, sizeof *rctx);
	rctx->memory_reference = seg1;
	rctx->count = 5;
	CHECK(call_cb(DAP_CMD_READ_MEMORY) == 0 && rctx->unreadable_bytes == 0 &&
	      strcmp(rctx->base64_data, "SEVMTE8=") == 0, "a mapped address is read");
	free(rctx->base64_data);
	UNCHANGED("read, mapped");

	memset(rctx, 0, sizeof *rctx);
	rctx->memory_reference = 0x14;
	rctx->count = 4;
	CHECK(call_cb(DAP_CMD_READ_MEMORY) == 0 && rctx->unreadable_bytes == 4 &&
	      rctx->base64_data && rctx->base64_data[0] == '\0', "read, unmapped: 4 unreadable, no data");
	free(rctx->base64_data);
	UNCHANGED("read, unmapped");

	memset(rctx, 0, sizeof *rctx);
	rctx->memory_reference = seg1 + 0x7FE;   /* the last two bytes of the page */
	rctx->count = 6;
	CHECK(call_cb(DAP_CMD_READ_MEMORY) == 0 && rctx->unreadable_bytes == 4 &&
	      rctx->base64_data && strlen(rctx->base64_data) == 4, "read over the end: 2 bytes, 4 unreadable");
	free(rctx->base64_data);
	UNCHANGED("read over the end");

	memset(wctx, 0, sizeof *wctx);
	wctx->memory_reference = 0x14;
	wctx->data = b64;
	CHECK(call_cb(DAP_CMD_WRITE_MEMORY) != 0 && wctx->bytes_written == 0, "write, unmapped: refused");
	UNCHANGED("write, unmapped");

	memset(wctx, 0, sizeof *wctx);
	wctx->memory_reference = seg1 + 0x7FE;
	wctx->data = b64;
	CHECK(call_cb(DAP_CMD_WRITE_MEMORY) != 0 && g_m.memory[0x87FE] == 0, "write over the end: nothing stored");
	UNCHANGED("write over the end");

	memset(wctx, 0, sizeof *wctx);
	wctx->memory_reference = seg1 + 0x7FE;
	wctx->data = b64;
	wctx->allow_partial = true;
	CHECK(call_cb(DAP_CMD_WRITE_MEMORY) == 0 && wctx->bytes_written == 2, "write over the end, partial: 2");
	UNCHANGED("partial write");

	memset(dctx, 0, sizeof *dctx);
	dctx->memory_reference = 0x14;
	dctx->instruction_count = 1;
	CHECK(call_cb(DAP_CMD_DISASSEMBLE) == 0 && strstr(dctx->instructions[0].instruction, "unreadable") != NULL,
	      "disassembly, unmapped: unreadable");
	free(dctx->instructions[0].address);
	free(dctx->instructions[0].instruction);
	free(dctx->instructions[0].symbol);
	free(dctx->instructions);
	UNCHANGED("disassembly, unmapped");

	char id[] = "V:0x00000014:4";
	char access[] = "write";
	char* ids[1] = { id };
	char* accesses[1] = { access };
	DAPBreakpoint bp[1];
	memset(bp, 0, sizeof bp);
	memset(bctx, 0, sizeof *bctx);
	bctx->breakpoint_count = 1;
	bctx->data_ids = ids;
	bctx->access_types = accesses;
	bctx->breakpoints = bp;
	CHECK(call_cb(DAP_CMD_SET_DATA_BREAKPOINTS) == 0 && !bp[0].verified && bp[0].message,
	      "watchpoint, unmapped: not verified");
	free(bp[0].message);
	UNCHANGED("watchpoint, unmapped");

	nd500_mmu_disable(&g_cpu);
}

int main(void) {
	printf("DAP adapter unit tests\n");

	nd500_machine_init(&g_m, 1024 * 1024);
	nd500_cpu_init(&g_cpu, &g_m);
	nd500_cpu_reset(&g_cpu);

	DAPServerConfig config;
	memset(&config, 0, sizeof(config));
	config.transport.type = DAP_TRANSPORT_TCP;
	config.transport.config.tcp.host = "localhost";
	config.transport.config.tcp.port = 0;
	g_srv = dap_server_create(&config);
	if (!g_srv) {
		printf("FATAL: dap_server_create failed\n");
		return 1;
	}
	if (nd500_dap_bind(&g_m, g_srv) != 0) {
		printf("FATAL: nd500_dap_bind failed\n");
		return 1;
	}
	/* Tests drive callbacks without a transport; mark session live */
	g_srv->attached = true;
	g_srv->is_running = false;

	test_instruction_breakpoints();
	test_conditional_breakpoints();
	test_data_breakpoint_info();
	test_set_data_breakpoints();
	test_register_watchpoints();
	test_memory_roundtrip();
	test_scopes_and_variables();
	test_evaluate();
	test_radix();
	test_execution_control();
	test_stack_trace();
	test_stack_trace_source_line();
	test_stack_trace_planc_line_range();
	test_disassemble();
	test_unmapped();

	printf("%d checks, %d failures\n", g_tests_run, g_tests_failed);
	return g_tests_failed == 0 ? 0 : 1;
}

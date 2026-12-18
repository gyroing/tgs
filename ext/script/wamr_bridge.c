/* WAMR-backed WebAssembly bridge for QuickJS (main thread + workers). */
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <pthread.h>
#include <wasm_c_api.h>
#include <quickjs.h>

#define WAMR_MAX_INSTS 128

struct wamr_cb {
	JSContext *js;
	wasm_store_t *store;
	int slot_id;
	JSValue fn;
	wasm_valkind_t *result_kinds;
	size_t nresults;
};

struct wamr_exp_func {
	wasm_func_t *fn;
	wasm_valkind_t *param_kinds;
	size_t nparams;
	wasm_valkind_t *result_kinds;
	size_t nresults;
};

struct wamr_slot {
	int used;
	JSContext *js;
	int js_exc_pending;
	wasm_engine_t *engine;
	wasm_store_t *store;
	wasm_module_t *module;
	wasm_instance_t *instance;
	wasm_memory_t *memory; /* borrowed from exports */
	JSValue mem_ab;        /* live zero-copy ArrayBuffer view of memory */
	void *mem_ptr;
	size_t mem_size;
	wasm_extern_vec_t imports;
	wasm_extern_vec_t exports;
	struct wamr_cb *imp_cbs;
	size_t n_imp_cbs;
	char **names;
	struct wamr_exp_func *exp_funcs;
	size_t nexports;
};

static struct wamr_slot g_slots[WAMR_MAX_INSTS];
static pthread_mutex_t g_wamr_lock = PTHREAD_MUTEX_INITIALIZER;

static char *wamr_strdup(const char *s)
{
	size_t n = s ? strlen(s) : 0;
	char *d = malloc(n + 1);
	if (d) {
		if (n > 0)
			memcpy(d, s, n);
		d[n] = '\0';
	}
	return d;
}

static void wamr_noop_free(JSRuntime *rt, void *opaque, void *ptr)
{
	(void)rt;
	(void)opaque;
	(void)ptr;
}

static int slot_valid_for(JSContext *js, int id)
{
	return id >= 0 && id < WAMR_MAX_INSTS &&
		g_slots[id].used && g_slots[id].js == js;
}

static void wamr_detach_mem(struct wamr_slot *s)
{
	if (s->js && !JS_IsUndefined(s->mem_ab)) {
		JS_DetachArrayBuffer(s->js, s->mem_ab);
		JS_FreeValue(s->js, s->mem_ab);
	}
	s->mem_ab = JS_UNDEFINED;
	s->mem_ptr = NULL;
	s->mem_size = 0;
}

static void wamr_free_slot(int id)
{
	struct wamr_slot *s;
	size_t i;

	if (id < 0 || id >= WAMR_MAX_INSTS || !g_slots[id].used)
		return;
	s = &g_slots[id];
	wamr_detach_mem(s);
	if (s->instance)
		wasm_instance_delete(s->instance);
	if (s->exports.data)
		wasm_extern_vec_delete(&s->exports);
	if (s->imports.data)
		wasm_extern_vec_delete(&s->imports);
	if (s->imp_cbs) {
		for (i = 0; i < s->n_imp_cbs; i++) {
			if (s->js && !JS_IsUndefined(s->imp_cbs[i].fn))
				JS_FreeValue(s->js, s->imp_cbs[i].fn);
			free(s->imp_cbs[i].result_kinds);
		}
		free(s->imp_cbs);
	}
	if (s->names) {
		for (i = 0; i < s->nexports; i++)
			free(s->names[i]);
		free(s->names);
	}
	if (s->exp_funcs) {
		for (i = 0; i < s->nexports; i++) {
			free(s->exp_funcs[i].param_kinds);
			free(s->exp_funcs[i].result_kinds);
		}
		free(s->exp_funcs);
	}
	if (s->module)
		wasm_module_delete(s->module);
	if (s->store)
		wasm_store_delete(s->store);
	if (s->engine)
		wasm_engine_delete(s->engine);

	pthread_mutex_lock(&g_wamr_lock);
	memset(s, 0, sizeof(*s));
	s->mem_ab = JS_UNDEFINED;
	pthread_mutex_unlock(&g_wamr_lock);
}

void soie_wamr_cleanup_ctx(JSContext *js)
{
	int i;
	if (!js)
		return;
	for (i = 0; i < WAMR_MAX_INSTS; i++) {
		if (g_slots[i].used && g_slots[i].js == js)
			wamr_free_slot(i);
	}
}

static void copy_wasm_name(const wasm_name_t *wn, char *out, size_t cap)
{
	size_t n = (wn && wn->data) ? wn->size : 0;

	if (!out || cap == 0)
		return;
	if (n >= cap)
		n = cap - 1;
	if (n > 0)
		memcpy(out, wn->data, n);
	out[n] = '\0';
}

static const char *valkind_str(wasm_valkind_t vk)
{
	switch (vk) {
	case WASM_I32: return "i32";
	case WASM_I64: return "i64";
	case WASM_F32: return "f32";
	case WASM_F64: return "f64";
	default: return "externref";
	}
}

static const char *externkind_str(wasm_externkind_t k)
{
	switch (k) {
	case WASM_EXTERN_FUNC: return "function";
	case WASM_EXTERN_GLOBAL: return "global";
	case WASM_EXTERN_TABLE: return "table";
	case WASM_EXTERN_MEMORY: return "memory";
	default: return "unknown";
	}
}

static JSValue wasm_val_to_js(JSContext *js, const wasm_val_t *v)
{
	if (!v)
		return JS_UNDEFINED;
	switch (v->kind) {
	case WASM_I32: return JS_NewInt32(js, v->of.i32);
	case WASM_I64: return JS_NewBigInt64(js, v->of.i64);
	case WASM_F32: return JS_NewFloat64(js, (double)v->of.f32);
	case WASM_F64: return JS_NewFloat64(js, v->of.f64);
	default: return JS_NULL;
	}
}

static void js_to_wasm_val(JSContext *js, JSValueConst av, wasm_valkind_t vk,
	wasm_val_t *out)
{
	memset(out, 0, sizeof(*out));
	out->kind = vk;
	if (vk == WASM_I32) {
		int32_t v = 0;
		JS_ToInt32(js, &v, av);
		out->of.i32 = v;
	} else if (vk == WASM_I64) {
		int64_t v = 0;
		if (JS_IsBigInt(js, av))
			JS_ToBigInt64(js, &v, av);
		else
			JS_ToInt64(js, &v, av);
		out->of.i64 = v;
	} else if (vk == WASM_F32) {
		double d = 0;
		JS_ToFloat64(js, &d, av);
		out->of.f32 = (float)d;
	} else if (vk == WASM_F64) {
		double d = 0;
		JS_ToFloat64(js, &d, av);
		out->of.f64 = d;
	} else {
		out->of.ref = NULL;
	}
}

static wasm_trap_t *wamr_js_func_cb(void *env, const wasm_val_vec_t *args,
	wasm_val_vec_t *results)
{
	struct wamr_cb *cb = (struct wamr_cb *)env;
	JSContext *js;
	JSValue stack_args[16], *js_args = stack_args, rv;
	size_t nargs = args ? args->size : 0;
	size_t nres = results ? results->size : 0;
	size_t i;

	if (!cb || !cb->js || JS_IsUndefined(cb->fn)) {
		for (i = 0; i < nres; i++) {
			memset(&results->data[i], 0, sizeof(results->data[i]));
			results->data[i].kind = (cb && i < cb->nresults) ?
				cb->result_kinds[i] : WASM_I32;
		}
		return NULL;
	}

	js = cb->js;
	if (nargs > 16) {
		js_args = malloc(nargs * sizeof(JSValue));
		if (!js_args) {
			wasm_byte_vec_t msg;
			wasm_trap_t *tr;
			wasm_byte_vec_new(&msg, 4, "OOM");
			tr = wasm_trap_new(cb->store, &msg);
			wasm_byte_vec_delete(&msg);
			return tr;
		}
	}
	for (i = 0; i < nargs; i++)
		js_args[i] = wasm_val_to_js(js, &args->data[i]);

	rv = JS_Call(js, cb->fn, JS_UNDEFINED, (int)nargs, js_args);
	for (i = 0; i < nargs; i++)
		JS_FreeValue(js, js_args[i]);
	if (js_args != stack_args)
		free(js_args);

	if (JS_IsException(rv)) {
		wasm_byte_vec_t msg;
		wasm_trap_t *tr;
		if (cb->slot_id >= 0 && cb->slot_id < WAMR_MAX_INSTS)
			g_slots[cb->slot_id].js_exc_pending = 1;
		wasm_byte_vec_new(&msg, 13, "JS exception");
		tr = wasm_trap_new(cb->store, &msg);
		wasm_byte_vec_delete(&msg);
		return tr;
	}

	for (i = 0; i < nres; i++) {
		wasm_valkind_t rk = (i < cb->nresults) ? cb->result_kinds[i] : WASM_I32;
		JSValue elem = (nres == 1) ? rv : JS_GetPropertyUint32(js, rv, (uint32_t)i);
		js_to_wasm_val(js, elem, rk, &results->data[i]);
		if (nres > 1)
			JS_FreeValue(js, elem);
	}
	JS_FreeValue(js, rv);
	return NULL;
}

static JSValue n_wasm_validate(JSContext *js, JSValueConst this_val, int argc,
	JSValueConst *argv)
{
	size_t len = 0;
	uint8_t *buf;
	wasm_engine_t *engine;
	wasm_store_t *store;
	wasm_byte_vec_t binary;
	bool ok;

	(void)this_val;
	if (argc < 1)
		return JS_FALSE;
	buf = JS_GetArrayBuffer(js, &len, argv[0]);
	if (!buf || len == 0)
		return JS_FALSE;
	engine = wasm_engine_new();
	store = engine ? wasm_store_new(engine) : NULL;
	if (!engine || !store) {
		if (store) wasm_store_delete(store);
		if (engine) wasm_engine_delete(engine);
		return JS_FALSE;
	}
	wasm_byte_vec_new(&binary, len, (const char *)buf);
	ok = wasm_module_validate(store, &binary);
	wasm_byte_vec_delete(&binary);
	wasm_store_delete(store);
	wasm_engine_delete(engine);
	return JS_NewBool(js, ok);
}

static JSValue n_wasm_inspect(JSContext *js, JSValueConst this_val, int argc,
	JSValueConst *argv)
{
	size_t len = 0, i;
	uint8_t *buf;
	wasm_engine_t *engine;
	wasm_store_t *store;
	wasm_module_t *mod;
	wasm_byte_vec_t binary;
	wasm_importtype_vec_t imps;
	wasm_exporttype_vec_t exps;
	JSValue out, imp_arr, exp_arr;

	(void)this_val;
	if (argc < 1)
		return JS_NULL;
	buf = JS_GetArrayBuffer(js, &len, argv[0]);
	if (!buf || len == 0)
		return JS_NULL;
	engine = wasm_engine_new();
	store = engine ? wasm_store_new(engine) : NULL;
	if (!engine || !store) {
		if (store) wasm_store_delete(store);
		if (engine) wasm_engine_delete(engine);
		return JS_NULL;
	}
	wasm_byte_vec_new(&binary, len, (const char *)buf);
	mod = wasm_module_new(store, &binary);
	wasm_byte_vec_delete(&binary);
	if (!mod) {
		wasm_store_delete(store);
		wasm_engine_delete(engine);
		return JS_NULL;
	}

	out = JS_NewObject(js);
	imp_arr = JS_NewArray(js);
	exp_arr = JS_NewArray(js);

	memset(&imps, 0, sizeof(imps));
	wasm_module_imports(mod, &imps);
	for (i = 0; i < imps.size; i++) {
		const wasm_importtype_t *it = imps.data[i];
		const wasm_externtype_t *xt = wasm_importtype_type(it);
		char mn[256], fn[256];
		JSValue item = JS_NewObject(js);
		copy_wasm_name(wasm_importtype_module(it), mn, sizeof(mn));
		copy_wasm_name(wasm_importtype_name(it), fn, sizeof(fn));
		JS_SetPropertyStr(js, item, "module", JS_NewString(js, mn));
		JS_SetPropertyStr(js, item, "name", JS_NewString(js, fn));
		JS_SetPropertyStr(js, item, "kind", JS_NewString(js, externkind_str(wasm_externtype_kind(xt))));
		JS_SetPropertyUint32(js, imp_arr, (uint32_t)i, item);
	}
	wasm_importtype_vec_delete(&imps);

	memset(&exps, 0, sizeof(exps));
	wasm_module_exports(mod, &exps);
	for (i = 0; i < exps.size; i++) {
		const wasm_exporttype_t *et = exps.data[i];
		const wasm_externtype_t *xt = wasm_exporttype_type(et);
		char en[256];
		JSValue item = JS_NewObject(js);
		copy_wasm_name(wasm_exporttype_name(et), en, sizeof(en));
		JS_SetPropertyStr(js, item, "name", JS_NewString(js, en));
		JS_SetPropertyStr(js, item, "kind", JS_NewString(js, externkind_str(wasm_externtype_kind(xt))));
		JS_SetPropertyUint32(js, exp_arr, (uint32_t)i, item);
	}
	wasm_exporttype_vec_delete(&exps);

	wasm_module_delete(mod);
	wasm_store_delete(store);
	wasm_engine_delete(engine);

	JS_SetPropertyStr(js, out, "imports", imp_arr);
	JS_SetPropertyStr(js, out, "exports", exp_arr);
	return out;
}

static JSValue n_wasm_instantiate(JSContext *js, JSValueConst this_val, int argc,
	JSValueConst *argv)
{
	size_t len = 0, k;
	uint8_t *buf;
	int id = -1, i;
	struct wamr_slot *s;
	wasm_byte_vec_t binary;
	wasm_importtype_vec_t imp_types;
	wasm_exporttype_vec_t ex_types;
	wasm_trap_t *trap = NULL;
	JSValue imp_obj = JS_UNDEFINED, out, exp_obj;

	(void)this_val;
	if (argc < 1)
		return JS_ThrowTypeError(js, "WebAssembly bytes required");
	buf = JS_GetArrayBuffer(js, &len, argv[0]);
	if (!buf || len == 0)
		return JS_ThrowTypeError(js, "Invalid WebAssembly ArrayBuffer");
	if (argc >= 2 && !JS_IsUndefined(argv[1]) && !JS_IsNull(argv[1])) {
		if (!JS_IsObject(argv[1]))
			return JS_ThrowTypeError(js, "WebAssembly importObject must be an object");
		imp_obj = argv[1];
	}

	pthread_mutex_lock(&g_wamr_lock);
	for (i = 0; i < WAMR_MAX_INSTS; i++) {
		if (!g_slots[i].used) {
			id = i;
			memset(&g_slots[id], 0, sizeof(g_slots[id]));
			g_slots[id].used = 1;
			g_slots[id].js = js;
			g_slots[id].mem_ab = JS_UNDEFINED;
			break;
		}
	}
	pthread_mutex_unlock(&g_wamr_lock);
	if (id < 0)
		return JS_ThrowInternalError(js, "WAMR instance table full");

	s = &g_slots[id];
	s->engine = wasm_engine_new();
	s->store = s->engine ? wasm_store_new(s->engine) : NULL;
	if (!s->engine || !s->store) {
		wamr_free_slot(id);
		return JS_ThrowInternalError(js, "WAMR store init failed");
	}

	wasm_byte_vec_new(&binary, len, (const char *)buf);
	s->module = wasm_module_new(s->store, &binary);
	wasm_byte_vec_delete(&binary);
	if (!s->module) {
		wamr_free_slot(id);
		return JS_ThrowTypeError(js, "WASM_COMPILE:WebAssembly module compile failed");
	}

	memset(&imp_types, 0, sizeof(imp_types));
	wasm_module_imports(s->module, &imp_types);
	if (imp_types.size > 0) {
		wasm_extern_vec_new_uninitialized(&s->imports, imp_types.size);
		s->imports.num_elems = imp_types.size;
		s->imp_cbs = calloc(imp_types.size, sizeof(struct wamr_cb));
		if (!s->imp_cbs) {
			wasm_importtype_vec_delete(&imp_types);
			wamr_free_slot(id);
			return JS_ThrowOutOfMemory(js);
		}
		s->n_imp_cbs = imp_types.size;
		for (k = 0; k < imp_types.size; k++) {
			s->imports.data[k] = NULL;
			s->imp_cbs[k].fn = JS_UNDEFINED;
		}
		for (k = 0; k < imp_types.size; k++) {
			const wasm_importtype_t *it = imp_types.data[k];
			const wasm_externtype_t *xt = wasm_importtype_type(it);
			wasm_externkind_t kind = wasm_externtype_kind(xt);
			char mod_name[256], fld_name[256];
			JSValue val = JS_UNDEFINED;

			copy_wasm_name(wasm_importtype_module(it), mod_name, sizeof(mod_name));
			copy_wasm_name(wasm_importtype_name(it), fld_name, sizeof(fld_name));

			if (!JS_IsUndefined(imp_obj)) {
				JSValue mod_v = JS_GetPropertyStr(js, imp_obj, mod_name);
				if (JS_IsException(mod_v)) {
					wasm_importtype_vec_delete(&imp_types);
					wamr_free_slot(id);
					return JS_EXCEPTION;
				}
				if (JS_IsObject(mod_v)) {
					val = JS_GetPropertyStr(js, mod_v, fld_name);
					if (JS_IsException(val)) {
						JS_FreeValue(js, mod_v);
						wasm_importtype_vec_delete(&imp_types);
						wamr_free_slot(id);
						return JS_EXCEPTION;
					}
				}
				JS_FreeValue(js, mod_v);
			}

			if (kind == WASM_EXTERN_FUNC) {
				const wasm_functype_t *ft = wasm_externtype_as_functype_const(xt);
				const wasm_valtype_vec_t *res_types;
				wasm_func_t *fn;
				size_t r;

				if (!JS_IsFunction(js, val)) {
					JS_FreeValue(js, val);
					wasm_importtype_vec_delete(&imp_types);
					wamr_free_slot(id);
					return JS_ThrowTypeError(js,
						"WASM_LINK:Import %s.%s must be a function",
						mod_name, fld_name);
				}
				res_types = ft ? wasm_functype_results(ft) : NULL;
				s->imp_cbs[k].js = js;
				s->imp_cbs[k].store = s->store;
				s->imp_cbs[k].slot_id = id;
				s->imp_cbs[k].fn = val; /* takes ownership */
				if (res_types && res_types->size > 0) {
					s->imp_cbs[k].result_kinds = malloc(
						res_types->size * sizeof(wasm_valkind_t));
					if (s->imp_cbs[k].result_kinds) {
						s->imp_cbs[k].nresults = res_types->size;
						for (r = 0; r < res_types->size; r++)
							s->imp_cbs[k].result_kinds[r] =
								wasm_valtype_kind(res_types->data[r]);
					}
				}
				fn = ft ? wasm_func_new_with_env(s->store, ft,
					wamr_js_func_cb, &s->imp_cbs[k], NULL) : NULL;
				s->imports.data[k] = fn ? wasm_func_as_extern(fn) : NULL;
			} else if (kind == WASM_EXTERN_GLOBAL) {
				const wasm_globaltype_t *gt = wasm_externtype_as_globaltype_const(xt);
				wasm_valkind_t vk = gt ?
					wasm_valtype_kind(wasm_globaltype_content(gt)) : WASM_I32;
				wasm_val_t init_v;
				wasm_global_t *gl;

				memset(&init_v, 0, sizeof(init_v));
				init_v.kind = vk;
				if (!JS_IsUndefined(val)) {
					if (JS_IsObject(val)) {
						JSValue gv = JS_GetPropertyStr(js, val, "value");
						if (!JS_IsException(gv) && !JS_IsUndefined(gv))
							js_to_wasm_val(js, gv, vk, &init_v);
						JS_FreeValue(js, gv);
					} else {
						js_to_wasm_val(js, val, vk, &init_v);
					}
				}
				JS_FreeValue(js, val);
				gl = gt ? wasm_global_new(s->store, gt, &init_v) : NULL;
				s->imports.data[k] = gl ? wasm_global_as_extern(gl) : NULL;
			} else if (kind == WASM_EXTERN_MEMORY || kind == WASM_EXTERN_TABLE) {
				JS_FreeValue(js, val);
				s->imports.data[k] = wasm_extern_new_empty(s->store, kind);
			} else {
				JS_FreeValue(js, val);
			}

			if (!s->imports.data[k]) {
				wasm_importtype_vec_delete(&imp_types);
				wamr_free_slot(id);
				return JS_ThrowTypeError(js,
					"WASM_LINK:Failed to prepare import %s.%s",
					mod_name, fld_name);
			}
		}
	}
	wasm_importtype_vec_delete(&imp_types);

	s->js_exc_pending = 0;
	s->instance = wasm_instance_new_with_args(s->store, s->module, &s->imports, &trap, 1024 * 1024, 64 * 1024);
	if (trap) {
		int had_exc = s->js_exc_pending;
		char tbuf[256];
		wasm_name_t tmsg;
		memset(&tmsg, 0, sizeof(tmsg));
		wasm_trap_message(trap, &tmsg);
		copy_wasm_name(&tmsg, tbuf, sizeof(tbuf));
		wasm_name_delete(&tmsg);
		wasm_trap_delete(trap);
		wamr_free_slot(id);
		if (had_exc)
			return JS_EXCEPTION;
		return JS_ThrowInternalError(js, "WASM_TRAP:%s",
			tbuf[0] ? tbuf : "WebAssembly start trap");
	}
	if (!s->instance) {
		wamr_free_slot(id);
		return JS_ThrowTypeError(js, "WASM_LINK:WebAssembly instantiate failed");
	}

	wasm_instance_exports(s->instance, &s->exports);
	wasm_module_exports(s->module, &ex_types);
	s->nexports = s->exports.size;
	if (s->nexports > 0) {
		s->names = calloc(s->nexports, sizeof(char *));
		s->exp_funcs = calloc(s->nexports, sizeof(struct wamr_exp_func));
	}

	out = JS_NewObject(js);
	exp_obj = JS_NewObject(js);
	JS_SetPropertyStr(js, out, "id", JS_NewInt32(js, id));

	for (i = 0; (size_t)i < s->nexports && (size_t)i < ex_types.size; i++) {
		const wasm_exporttype_t *et = ex_types.data[i];
		const wasm_name_t *wn = wasm_exporttype_name(et);
		const wasm_externtype_t *xt = wasm_exporttype_type(et);
		wasm_externkind_t kind = wasm_externtype_kind(xt);
		char name[256];

		copy_wasm_name(wn, name, sizeof(name));
		if (s->names)
			s->names[i] = wamr_strdup(name);
		if (kind == WASM_EXTERN_FUNC) {
			if (s->exp_funcs && s->exports.data[i]) {
				wasm_func_t *fn = wasm_extern_as_func(s->exports.data[i]);
				wasm_functype_t *ft = fn ? wasm_func_type(fn) : NULL;
				const wasm_valtype_vec_t *pt = ft ? wasm_functype_params(ft) : NULL;
				const wasm_valtype_vec_t *rt = ft ? wasm_functype_results(ft) : NULL;
				size_t j;
				s->exp_funcs[i].fn = fn;
				if (pt && pt->size > 0) {
					s->exp_funcs[i].param_kinds = malloc(pt->size * sizeof(wasm_valkind_t));
					if (s->exp_funcs[i].param_kinds) {
						s->exp_funcs[i].nparams = pt->size;
						for (j = 0; j < pt->size; j++)
							s->exp_funcs[i].param_kinds[j] = wasm_valtype_kind(pt->data[j]);
					}
				}
				if (rt && rt->size > 0) {
					s->exp_funcs[i].result_kinds = malloc(rt->size * sizeof(wasm_valkind_t));
					if (s->exp_funcs[i].result_kinds) {
						s->exp_funcs[i].nresults = rt->size;
						for (j = 0; j < rt->size; j++)
							s->exp_funcs[i].result_kinds[j] = wasm_valtype_kind(rt->data[j]);
					}
				}
				if (ft)
					wasm_functype_delete(ft);
			}
			JS_SetPropertyStr(js, exp_obj, name, JS_NewInt32(js, i));
		} else if (kind == WASM_EXTERN_MEMORY) {
			if (!s->memory && s->exports.data[i])
				s->memory = wasm_extern_as_memory(s->exports.data[i]);
			JS_SetPropertyStr(js, exp_obj, name, JS_NewString(js, "memory"));
		} else if (kind == WASM_EXTERN_GLOBAL) {
			const wasm_globaltype_t *gt = wasm_externtype_as_globaltype_const(xt);
			wasm_valkind_t vk = gt ?
				wasm_valtype_kind(wasm_globaltype_content(gt)) : WASM_I32;
			int mut = gt ? (wasm_globaltype_mutability(gt) == WASM_VAR) : 0;
			JSValue gmeta = JS_NewObject(js);
			JS_SetPropertyStr(js, gmeta, "kind", JS_NewString(js, "global"));
			JS_SetPropertyStr(js, gmeta, "value", JS_NewString(js, valkind_str(vk)));
			JS_SetPropertyStr(js, gmeta, "mutable", JS_NewBool(js, mut));
			JS_SetPropertyStr(js, exp_obj, name, gmeta);
		} else if (kind == WASM_EXTERN_TABLE) {
			JS_SetPropertyStr(js, exp_obj, name, JS_NewString(js, "table"));
		}
	}
	wasm_exporttype_vec_delete(&ex_types);
	JS_SetPropertyStr(js, out, "exports", exp_obj);
	return out;
}

static int find_export_idx(struct wamr_slot *s, const char *name, size_t *out_idx)
{
	size_t i;
	for (i = 0; i < s->nexports; i++) {
		if (s->names && s->names[i] && strcmp(s->names[i], name) == 0) {
			*out_idx = i;
			return 1;
		}
	}
	return 0;
}

static JSValue n_wasm_call(JSContext *js, JSValueConst this_val, int argc,
	JSValueConst *argv)
{
	int32_t id = -1;
	struct wamr_slot *s;
	size_t idx = 0, nparams = 0, nresults = 0, i;
	wasm_func_t *fn = NULL;
	const wasm_valkind_t *param_kinds = NULL;
	wasm_val_t stack_args[16], stack_rets[4];
	wasm_val_vec_t args, rets;
	wasm_trap_t *trap = NULL;
	JSValue ret = JS_UNDEFINED;

	(void)this_val;
	if (argc < 2)
		return JS_ThrowTypeError(js, "wasmCall(id, nameOrIdx, ...args)");
	JS_ToInt32(js, &id, argv[0]);
	if (!slot_valid_for(js, id))
		return JS_ThrowRangeError(js, "Invalid WAMR instance id");

	s = &g_slots[id];
	if (JS_IsNumber(argv[1])) {
		int32_t eidx = -1;
		JS_ToInt32(js, &eidx, argv[1]);
		if (eidx < 0 || (size_t)eidx >= s->nexports || !s->exports.data[eidx])
			return JS_ThrowTypeError(js, "WAMR export function not found");
		idx = (size_t)eidx;
	} else {
		const char *fname = JS_ToCString(js, argv[1]);
		if (!fname)
			return JS_EXCEPTION;
		if (!find_export_idx(s, fname, &idx) || !s->exports.data[idx]) {
			JS_FreeCString(js, fname);
			return JS_ThrowTypeError(js, "WAMR export function not found");
		}
		JS_FreeCString(js, fname);
	}

	if (s->exp_funcs && s->exp_funcs[idx].fn) {
		fn = s->exp_funcs[idx].fn;
		param_kinds = s->exp_funcs[idx].param_kinds;
		nparams = s->exp_funcs[idx].nparams;
		nresults = s->exp_funcs[idx].nresults;
	} else {
		fn = wasm_extern_as_func(s->exports.data[idx]);
		if (!fn)
			return JS_ThrowTypeError(js, "WAMR export is not a function");
	}

	memset(&args, 0, sizeof(args));
	memset(&rets, 0, sizeof(rets));
	if (nparams > 0) {
		if (nparams <= 16) {
			args.size = nparams;
			args.num_elems = nparams;
			args.size_of_elem = sizeof(wasm_val_t);
			args.data = stack_args;
		} else {
			wasm_val_vec_new_uninitialized(&args, nparams);
			args.num_elems = nparams;
		}
		for (i = 0; i < nparams; i++) {
			wasm_valkind_t vk = param_kinds ? param_kinds[i] : WASM_I32;
			JSValue av = (2 + (int)i < argc) ? argv[2 + (int)i] : JS_UNDEFINED;
			js_to_wasm_val(js, av, vk, &args.data[i]);
		}
	}
	if (nresults > 0) {
		if (nresults <= 4) {
			rets.size = nresults;
			rets.num_elems = nresults;
			rets.size_of_elem = sizeof(wasm_val_t);
			rets.data = stack_rets;
		} else {
			wasm_val_vec_new_uninitialized(&rets, nresults);
			rets.num_elems = nresults;
		}
	}

	s->js_exc_pending = 0;
	trap = wasm_func_call(fn, &args, &rets);
	if (args.data && args.data != stack_args)
		wasm_val_vec_delete(&args);

	/* If Wasm grew linear memory during the call, detach stale ArrayBuffer */
	if (s->memory && !JS_IsUndefined(s->mem_ab)) {
		void *cur_p = wasm_memory_data(s->memory);
		size_t cur_sz = wasm_memory_data_size(s->memory);
		if (cur_p != s->mem_ptr || cur_sz != s->mem_size)
			wamr_detach_mem(s);
	}

	if (trap) {
		int had_exc = s->js_exc_pending;
		char tbuf[256];
		wasm_name_t tmsg;
		memset(&tmsg, 0, sizeof(tmsg));
		wasm_trap_message(trap, &tmsg);
		copy_wasm_name(&tmsg, tbuf, sizeof(tbuf));
		wasm_name_delete(&tmsg);
		if (rets.data && rets.data != stack_rets)
			wasm_val_vec_delete(&rets);
		wasm_trap_delete(trap);
		s->js_exc_pending = 0;
		if (had_exc)
			return JS_EXCEPTION;
		return JS_ThrowInternalError(js, "WASM_TRAP:%s",
			tbuf[0] ? tbuf : "WebAssembly trap");
	}

	if (nresults == 0) {
		ret = JS_UNDEFINED;
	} else if (nresults == 1) {
		ret = wasm_val_to_js(js, &rets.data[0]);
	} else {
		ret = JS_NewArray(js);
		for (i = 0; i < nresults; i++)
			JS_SetPropertyUint32(js, ret, (uint32_t)i,
				wasm_val_to_js(js, &rets.data[i]));
	}
	if (rets.data && rets.data != stack_rets)
		wasm_val_vec_delete(&rets);
	return ret;
}

static JSValue n_wasm_mem_bytes(JSContext *js, JSValueConst this_val, int argc,
	JSValueConst *argv)
{
	int32_t id = -1;
	struct wamr_slot *s;
	char *data;
	size_t size;

	(void)this_val;
	if (argc < 1)
		return JS_NULL;
	JS_ToInt32(js, &id, argv[0]);
	if (!slot_valid_for(js, id) || !g_slots[id].memory)
		return JS_NULL;
	s = &g_slots[id];
	data = wasm_memory_data(s->memory);
	size = wasm_memory_data_size(s->memory);
	if (!JS_IsUndefined(s->mem_ab) && s->mem_ptr == data && s->mem_size == size)
		return JS_DupValue(js, s->mem_ab);
	wamr_detach_mem(s);
	if (!data || size == 0) {
		s->mem_ab = JS_NewArrayBufferCopy(js, (const uint8_t *)"", 0);
	} else {
		s->mem_ab = JS_NewArrayBuffer(js, (uint8_t *)data, size,
			wamr_noop_free, NULL, 0);
	}
	if (JS_IsException(s->mem_ab)) {
		s->mem_ab = JS_UNDEFINED;
		return JS_EXCEPTION;
	}
	s->mem_ptr = data;
	s->mem_size = size;
	return JS_DupValue(js, s->mem_ab);
}

static JSValue n_wasm_global_get(JSContext *js, JSValueConst this_val, int argc,
	JSValueConst *argv)
{
	int32_t id = -1;
	const char *gname;
	struct wamr_slot *s;
	size_t idx = 0;
	wasm_global_t *gl;
	wasm_val_t val;

	(void)this_val;
	if (argc < 2)
		return JS_UNDEFINED;
	JS_ToInt32(js, &id, argv[0]);
	if (!slot_valid_for(js, id))
		return JS_UNDEFINED;
	gname = JS_ToCString(js, argv[1]);
	if (!gname)
		return JS_EXCEPTION;
	s = &g_slots[id];
	if (!find_export_idx(s, gname, &idx) || !s->exports.data[idx]) {
		JS_FreeCString(js, gname);
		return JS_UNDEFINED;
	}
	JS_FreeCString(js, gname);
	gl = wasm_extern_as_global(s->exports.data[idx]);
	if (!gl)
		return JS_UNDEFINED;
	memset(&val, 0, sizeof(val));
	wasm_global_get(gl, &val);
	return wasm_val_to_js(js, &val);
}

static JSValue n_wasm_global_set(JSContext *js, JSValueConst this_val, int argc,
	JSValueConst *argv)
{
	int32_t id = -1;
	const char *gname;
	struct wamr_slot *s;
	size_t idx = 0;
	wasm_global_t *gl;
	wasm_globaltype_t *gt;
	wasm_valkind_t vk;
	wasm_val_t val;

	(void)this_val;
	if (argc < 3)
		return JS_UNDEFINED;
	JS_ToInt32(js, &id, argv[0]);
	if (!slot_valid_for(js, id))
		return JS_ThrowRangeError(js, "Invalid WAMR instance id");
	gname = JS_ToCString(js, argv[1]);
	if (!gname)
		return JS_EXCEPTION;
	s = &g_slots[id];
	if (!find_export_idx(s, gname, &idx) || !s->exports.data[idx]) {
		JS_FreeCString(js, gname);
		return JS_ThrowTypeError(js, "WAMR export global not found");
	}
	JS_FreeCString(js, gname);
	gl = wasm_extern_as_global(s->exports.data[idx]);
	if (!gl)
		return JS_ThrowTypeError(js, "WAMR export is not a global");
	gt = wasm_global_type(gl);
	if (!gt)
		return JS_ThrowTypeError(js, "Invalid global type");
	if (wasm_globaltype_mutability(gt) != WASM_VAR) {
		wasm_globaltype_delete(gt);
		return JS_ThrowTypeError(js, "Cannot set immutable WebAssembly.Global");
	}
	vk = wasm_valtype_kind(wasm_globaltype_content(gt));
	wasm_globaltype_delete(gt);
	js_to_wasm_val(js, argv[2], vk, &val);
	wasm_global_set(gl, &val);
	return JS_UNDEFINED;
}

static JSValue n_wasm_free(JSContext *js, JSValueConst this_val, int argc,
	JSValueConst *argv)
{
	int32_t id = -1;

	(void)this_val;
	if (argc >= 1) {
		JS_ToInt32(js, &id, argv[0]);
		if (slot_valid_for(js, id))
			wamr_free_slot(id);
	}
	return JS_UNDEFINED;
}

const JSCFunctionListEntry soie_wamr_natives[] = {
	JS_CFUNC_DEF("wasmValidate", 1, n_wasm_validate),
	JS_CFUNC_DEF("wasmInspect", 1, n_wasm_inspect),
	JS_CFUNC_DEF("wasmInstantiate", 2, n_wasm_instantiate),
	JS_CFUNC_DEF("wasmCall", 2, n_wasm_call),
	JS_CFUNC_DEF("wasmMemBytes", 1, n_wasm_mem_bytes),
	JS_CFUNC_DEF("wasmGlobalGet", 2, n_wasm_global_get),
	JS_CFUNC_DEF("wasmGlobalSet", 3, n_wasm_global_set),
	JS_CFUNC_DEF("wasmFree", 1, n_wasm_free),
};

const size_t soie_wamr_natives_count =
	sizeof(soie_wamr_natives) / sizeof(soie_wamr_natives[0]);

/*
 * The web platform for Soie's script extension, written over the
 * natives of script.c (the __soie object). Run first in every page.
 *
 * Wrappers for nodes are made by C with the prototype protoFor()
 * returns; their constructors are never called. Lists (childNodes,
 * querySelectorAll...) are plain arrays, made on each access: no live
 * collections.
 */
(function (api) {
'use strict';
const g = globalThis;
delete g.__soie;
/* the engine's own: CSP may take the page's away (lockEval()) */
const evalNative = g.eval, FunctionNative = g.Function;

/* Soie node types and namespaces, and the DOM's */
const S_DOC = 1, S_FRAG = 2, S_DOCTYPE = 3, S_EL = 4, S_TEXT = 5, S_COMMENT = 6;
const NODE_TYPE = [0, 9, 11, 10, 1, 3, 8];
const NS_URI = [null, 'http://www.w3.org/1999/xhtml',
	'http://www.w3.org/2000/svg', 'http://www.w3.org/1998/Math/MathML',
	'http://www.w3.org/1999/xlink',
	'http://www.w3.org/XML/1998/namespace', 'http://www.w3.org/2000/xmlns/'];
const NS_HTML = 1, NS_SVG = 2;

let document = null;	/* the document's wrapper, from setDocument() */
const LISTENERS = Symbol('listeners');
const HANDLERS = Symbol('handlers');
const STYLE = Symbol('style');
/* A microtask on the engine's own job queue: a page may replace
 * Promise and its then (core-js's polyfill does, on the BBC, then
 * queues its jobs with queueMicrotask: ours would run on its own) */
const RESOLVED = Promise.resolve(), THEN = Promise.prototype.then;

function report(e) {
	let s;
	try {
		s = e && e.stack ? e + '\n' + e.stack : String(e);
	} catch (x) {
		s = 'error';
	}
	api.message(2, s);
	/* in a worker, an error event on its Worker too */
	if (api.worker)
		api.workerError(String(e));
}

function str(v) {
	return v === undefined ? 'undefined' : v === null ? 'null' : String(v);
}

/* DOMException */
const EXC = { IndexSizeError: 1, HierarchyRequestError: 3,
	WrongDocumentError: 4, InvalidCharacterError: 5,
	NoModificationAllowedError: 7, NotFoundError: 8,
	NotSupportedError: 9, InvalidStateError: 11, SyntaxError: 12,
	InvalidAccessError: 15, SecurityError: 18, NetworkError: 19,
	AbortError: 20, QuotaExceededError: 22, TimeoutError: 23,
	DataCloneError: 25 };
class DOMException extends Error {
	constructor(message = '', name = 'Error') {
		super(message);
		this.name = name;
	}
	get code() { return EXC[this.name] || 0; }
}
for (const k in EXC)
	DOMException[k.replace(/([a-z])([A-Z])/g, '$1_$2').toUpperCase()
		.replace(/_ERROR$/, '_ERR')] = EXC[k];

function list(a) {
	a.item = (i) => a[i] === undefined ? null : a[i];
	return a;
}

/* Live HTMLCollection (DOM 4.2.10): re-queries when document gen changes */
function liveList(fn) {
	let gen = -1, arr = [];
	const sync = () => {
		const cg = api.gen();
		if (cg !== gen) {
			gen = cg;
			arr = fn();
		}
		return arr;
	};
	const base = Object.create(typeof HTMLCollection === 'function' ?
		HTMLCollection.prototype : Array.prototype);
	return new Proxy(base, {
		get(t, p, recv) {
			if (p === 'length')
				return sync().length;
			if (p === Symbol.iterator)
				return () => sync()[Symbol.iterator]();
			if (p === 'item')
				return (i) => sync()[i >>> 0] || null;
			if (p === 'namedItem')
				return (name) => {
					const s = String(name);
					for (const el of sync())
						if (api.getAttr(el, 'id') === s || api.getAttr(el, 'name') === s)
							return el;
					return null;
				};
			if (p === 'forEach')
				return (cb, th) => sync().forEach(cb, th);
			if (typeof p === 'string') {
				const idx = +p;
				if (idx >= 0 && String(idx >>> 0) === p)
					return sync()[idx];
			}
			const v = Reflect.get(t, p, recv);
			if (v !== undefined)
				return v;
			if (typeof p === 'string' && p) {
				for (const el of sync())
					if (api.getAttr(el, 'id') === p || api.getAttr(el, 'name') === p)
						return el;
			}
			return undefined;
		},
		has(t, p) {
			if (typeof p === 'string') {
				const idx = +p;
				if (idx >= 0 && String(idx >>> 0) === p)
					return idx < sync().length;
			}
			return p in t;
		},
		ownKeys() {
			const n = sync().length, k = [];
			for (let i = 0; i < n; i++)
				k.push(String(i));
			return k;
		},
		getOwnPropertyDescriptor(t, p) {
			if (typeof p === 'string') {
				const idx = +p;
				if (idx >= 0 && String(idx >>> 0) === p) {
					const a = sync();
					if (idx < a.length)
						return { configurable: true, enumerable: true, writable: false, value: a[idx] };
				}
			}
			return Reflect.getOwnPropertyDescriptor(t, p);
		},
	});
}

/* Events */

class Event {
	constructor(type, init = {}) {
		if (arguments.length < 1)
			throw new TypeError('Event: type required');
		this.type = String(type);
		this.bubbles = !!init.bubbles;
		this.cancelable = !!init.cancelable;
		this.composed = !!init.composed;
		this.defaultPrevented = false;
		this.isTrusted = false;
		this.target = null;
		this.currentTarget = null;
		this.eventPhase = 0;
		this.timeStamp = api.now() - start;
		this._stop = false;
		this._stopNow = false;
		this._passive = false;
	}
	get srcElement() { return this.target; }
	get returnValue() { return !this.defaultPrevented; }
	set returnValue(v) { if (!v) this.preventDefault(); }
	get cancelBubble() { return this._stop; }
	set cancelBubble(v) { if (v) this._stop = true; }
	preventDefault() {
		if (this.cancelable && !this._passive)
			this.defaultPrevented = true;
	}
	stopPropagation() { this._stop = true; }
	stopImmediatePropagation() { this._stop = this._stopNow = true; }
	composedPath() { return composedPath(this); }
	initEvent(type, bubbles, cancelable) {
		this.type = String(type);
		this.bubbles = !!bubbles;
		this.cancelable = !!cancelable;
	}
}
Event.NONE = 0;
Event.CAPTURING_PHASE = 1;
Event.AT_TARGET = 2;
Event.BUBBLING_PHASE = 3;

class CustomEvent extends Event {
	constructor(type, init = {}) {
		super(type, init);
		this.detail = init.detail === undefined ? null : init.detail;
	}
	initCustomEvent(type, b, c, detail) {
		this.initEvent(type, b, c);
		this.detail = detail;
	}
}
class UIEvent extends Event {
	constructor(type, init = {}) {
		super(type, init);
		this.view = init.view || null;
		this.detail = init.detail || 0;
	}
}
class MouseEvent extends UIEvent {
	constructor(type, init = {}) {
		super(type, init);
		for (const k of ['clientX', 'clientY', 'screenX', 'screenY',
			'button', 'buttons'])
			this[k] = +init[k] || 0;
		for (const k of ['ctrlKey', 'shiftKey', 'altKey', 'metaKey'])
			this[k] = !!init[k];
		this.relatedTarget = init.relatedTarget || null;
	}
	get pageX() { return this.clientX + g.scrollX; }
	get pageY() { return this.clientY + g.scrollY; }
	get x() { return this.clientX; }
	get y() { return this.clientY; }
	get offsetX() {
		const r = this.target && this.target.getBoundingClientRect ? this.target.getBoundingClientRect() : null;
		return r ? this.clientX - r.left : this.clientX;
	}
	get offsetY() {
		const r = this.target && this.target.getBoundingClientRect ? this.target.getBoundingClientRect() : null;
		return r ? this.clientY - r.top : this.clientY;
	}
	get which() { return this.button + 1; }
	getModifierState(k) {
		return { Control: this.ctrlKey, Shift: this.shiftKey,
			Alt: this.altKey, Meta: this.metaKey }[k] || false;
	}
}
class PointerEvent extends MouseEvent {
	constructor(type, init = {}) {
		super(type, init);
		this.pointerId = init.pointerId || 1;
		this.pointerType = init.pointerType || 'mouse';
		this.isPrimary = true;
	}
}
class WheelEvent extends MouseEvent {
	constructor(type, init = {}) {
		super(type, init);
		this.deltaX = init.deltaX || 0;
		this.deltaY = init.deltaY || 0;
		this.deltaZ = 0;
		this.deltaMode = 0;
	}
}
const KEY_CODES = { Enter: 13, Tab: 9, Escape: 27, Backspace: 8,
	Delete: 46, ' ': 32, ArrowLeft: 37, ArrowUp: 38, ArrowRight: 39,
	ArrowDown: 40, Home: 36, End: 35, PageUp: 33, PageDown: 34,
	Shift: 16, Control: 17, Alt: 18 };
class KeyboardEvent extends UIEvent {
	constructor(type, init = {}) {
		super(type, init);
		this.key = init.key || '';
		this.code = init.code || (this.key === ' ' ? 'Space' :
			this.key.length === 1 ?
			(/[a-z]/i.test(this.key) ? 'Key' + this.key.toUpperCase() :
			 /[0-9]/.test(this.key) ? 'Digit' + this.key : '') :
			this.key);
		for (const k of ['ctrlKey', 'shiftKey', 'altKey', 'metaKey',
			'repeat', 'isComposing'])
			this[k] = !!init[k];
		this.location = 0;
	}
	get keyCode() {
		if (KEY_CODES[this.key])
			return KEY_CODES[this.key];
		return this.key.length === 1 ?
			this.key.toUpperCase().charCodeAt(0) : 0;
	}
	get which() { return this.keyCode; }
	get charCode() {
		return this.type === 'keypress' && this.key.length === 1 ?
			this.key.charCodeAt(0) : 0;
	}
	getModifierState(k) {
		return { Control: this.ctrlKey, Shift: this.shiftKey,
			Alt: this.altKey, Meta: this.metaKey }[k] || false;
	}
}
class FocusEvent extends UIEvent {
	constructor(type, init = {}) {
		super(type, init);
		this.relatedTarget = init.relatedTarget || null;
	}
}
class InputEvent extends UIEvent {
	constructor(type, init = {}) {
		super(type, init);
		this.data = init.data === undefined ? null : init.data;
		this.dataTransfer = init.dataTransfer || null;
		this.inputType = init.inputType || '';
		this.isComposing = !!init.isComposing;
		this._targetRanges = init.targetRanges ? Array.from(init.targetRanges) : [];
	}
	getTargetRanges() { return this._targetRanges.slice(); }
}
class SubmitEvent extends Event {
	constructor(type, init = {}) {
		super(type, init);
		this.submitter = init.submitter || null;
	}
}
class ToggleEvent extends Event {
	constructor(type, init = {}) {
		super(type, init);
		this.oldState = init.oldState !== undefined ? String(init.oldState) : '';
		this.newState = init.newState !== undefined ? String(init.newState) : '';
	}
}
class DataTransfer {
	constructor() {
		this._files = [];
		this._data = new Map();
		this.dropEffect = 'none';
		this.effectAllowed = 'all';
		const self = this;
		this.items = {
			get length() { return self._files.length; },
			add(f) { if (f instanceof File) self._files.push(f); },
			clear() { self._files.length = 0; },
			[Symbol.iterator]() {
				return self._files.map((f) => ({
					kind: 'file', type: f.type, getAsFile: () => f
				}))[Symbol.iterator]();
			}
		};
	}
	get files() { return list(this._files.slice()); }
	get types() {
		const t = [...this._data.keys()];
		if (this._files.length && !t.includes('Files')) t.push('Files');
		return t;
	}
	getData(type) { return this._data.get(String(type)) || ''; }
	setData(type, val) { this._data.set(String(type), String(val)); }
	clearData(type) { type ? this._data.delete(String(type)) : this._data.clear(); }
}
class DragEvent extends MouseEvent {
	constructor(type, init = {}) {
		super(type, init);
		this.dataTransfer = init.dataTransfer || new DataTransfer();
	}
}
class ClipboardEvent extends Event {
	constructor(type, init = {}) {
		super(type, init);
		this.clipboardData = init.clipboardData || new DataTransfer();
	}
}
class AnimationEvent extends Event {
	constructor(type, init = {}) {
		super(type, init);
		this.animationName = init.animationName || '';
		this.elapsedTime = init.elapsedTime || 0;
		this.pseudoElement = init.pseudoElement || '';
	}
}
class TransitionEvent extends Event {
	constructor(type, init = {}) {
		super(type, init);
		this.propertyName = init.propertyName || '';
		this.elapsedTime = init.elapsedTime || 0;
		this.pseudoElement = init.pseudoElement || '';
	}
}
class ProgressEvent extends Event {
	constructor(type, init = {}) {
		super(type, init);
		this.lengthComputable = !!init.lengthComputable;
		this.loaded = init.loaded || 0;
		this.total = init.total || 0;
	}
}
class ErrorEvent extends Event {
	constructor(type, init = {}) {
		super(type, init);
		this.message = init.message || '';
		this.error = init.error || null;
		this.filename = init.filename || '';
		this.lineno = init.lineno || 0;
		this.colno = 0;
	}
}
class CloseEvent extends Event {
	constructor(type, init = {}) {
		super(type, init);
		this.wasClean = !!init.wasClean;
		this.code = init.code === undefined ? 0 : (init.code >>> 0) & 0xffff;
		this.reason = init.reason === undefined ? '' : String(init.reason);
	}
}
class StorageEvent extends Event {
	constructor(type, init = {}) {
		super(type, init);
		this.key = init.key === undefined ? null : (init.key === null ? null : String(init.key));
		this.oldValue = init.oldValue === undefined ? null : (init.oldValue === null ? null : String(init.oldValue));
		this.newValue = init.newValue === undefined ? null : (init.newValue === null ? null : String(init.newValue));
		this.url = init.url === undefined ? '' : String(init.url);
		this.storageArea = init.storageArea || null;
	}
	initStorageEvent(type, bubbles, cancelable, key, oldValue, newValue, url, storageArea) {
		this.initEvent(type, bubbles, cancelable);
		this.key = key === undefined ? null : key;
		this.oldValue = oldValue === undefined ? null : oldValue;
		this.newValue = newValue === undefined ? null : newValue;
		this.url = url === undefined ? '' : String(url);
		this.storageArea = storageArea || null;
	}
}
/* Not fired yet (no rejection tracking): there for pages that test
 * it, core-js replaces the native Promise when it is missing */
class PromiseRejectionEvent extends Event {
	constructor(type, init = {}) {
		super(type, init);
		this.promise = init.promise;
		this.reason = init.reason;
	}
}
class PopStateEvent extends Event {
	constructor(type, init = {}) {
		super(type, init);
		this.state = init.state === undefined ? null : init.state;
	}
}
class HashChangeEvent extends Event {
	constructor(type, init = {}) {
		super(type, init);
		this.oldURL = init.oldURL || '';
		this.newURL = init.newURL || '';
	}
}
class MessageEvent extends Event {
	constructor(type, init = {}) {
		super(type, init);
		this.data = init.data === undefined ? null : init.data;
		this.origin = init.origin || '';
		this.source = init.source || null;
		this.ports = init.ports ? Array.from(init.ports) : [];
	}
}

class EventTarget {
	addEventListener(type, fn, opts) {
		if (type === 'message' && this instanceof MessagePort)
			this.start();
		if (!fn)
			return;
		const capture = typeof opts === 'boolean' ? opts :
			!!(opts && opts.capture);
		const once = !!(opts && typeof opts === 'object' && opts.once);
		const passive = !!(opts && typeof opts === 'object' &&
			opts.passive);
		const m = this[LISTENERS] || (this[LISTENERS] = Object.create(null));
		const l = m[type] || (m[type] = []);
		if (l.some((x) => x.fn === fn && x.capture === capture))
			return;
		const entry = { fn, capture, once, passive };
		l.push(entry);
		if (type === 'transitionend' && typeof Element === 'function' &&
		    this instanceof Element) {
			transEls.add(this);
			transSig.set(this, null);
			scheduleTransitionEnd();
		}
		if (opts && typeof opts === 'object' && opts.signal)
			opts.signal.addEventListener('abort',
				() => this.removeEventListener(type, fn, opts));
	}
	removeEventListener(type, fn, opts) {
		const capture = typeof opts === 'boolean' ? opts :
			!!(opts && opts.capture);
		const m = this[LISTENERS];
		if (!m || !m[type])
			return;
		const i = m[type].findIndex((x) => x.fn === fn &&
			x.capture === capture);
		if (i >= 0) {
			m[type][i].removed = true;
			m[type].splice(i, 1);
		}
	}
	dispatchEvent(ev) {
		if (!(ev instanceof Event))
			throw new TypeError('dispatchEvent: not an Event');
		return dispatch(this, ev);
	}
}

/* Cross-frame WindowProxy and MessagePort transfer state */
const natives = new WeakSet();
const localPorts = new Map();
const winProxies = new Map();
const _finfo = (!api.worker && api.frameInfo) ? api.frameInfo() : null;
const myWinId = _finfo ? (_finfo[0] || 0) : 0;
const parentWinId = _finfo ? (_finfo[1] || 0) : 0;
const topWinId = _finfo ? (_finfo[2] || 0) : 0;
const initialWindowName = _finfo ? (_finfo[3] || '') : '';
const docReferrer = _finfo ? (_finfo[4] || '') : '';

function parsePostArgs(targetOrigin, transfer) {
	if (targetOrigin && typeof targetOrigin === 'object') {
		return [
			targetOrigin.targetOrigin === undefined ? '/' :
				String(targetOrigin.targetOrigin),
			targetOrigin.transfer || null,
		];
	}
	return [
		targetOrigin === undefined ? '*' : String(targetOrigin),
		transfer || null,
	];
}

function unwrapTransfer(transfer) {
	return transfer && !Array.isArray(transfer) &&
		typeof transfer === 'object' && 'transfer' in transfer ?
		transfer.transfer : transfer;
}

const _wireErrCtors = {
Error, TypeError, RangeError, SyntaxError,
ReferenceError, URIError, EvalError,
};

function encodeTransferData(v, portMap, seen = new WeakMap()) {
if (v === null || typeof v !== 'object')
return v;
if (portMap && portMap.has(v))
return { __soie_w__: 'port', id: portMap.get(v) };
if (v instanceof DataView)
return { __soie_w__: 'DataView', b: v.buffer, o: v.byteOffset, l: v.byteLength };
if (v instanceof ArrayBuffer || (typeof SharedArrayBuffer === 'function' && v instanceof SharedArrayBuffer) || ArrayBuffer.isView(v) || v instanceof Date)
return v;
if (v instanceof RegExp)
return { __soie_w__: 'RegExp', s: v.source, f: v.flags };
if (typeof File !== 'undefined' && v instanceof File)
return { __soie_w__: 'File', b: v._b, t: v.type || '', n: v.name || '', m: v.lastModified || 0 };
if (typeof Blob !== 'undefined' && v instanceof Blob)
return { __soie_w__: 'Blob', b: v._b, t: v.type || '' };
if (typeof WebAssemblyModule !== 'undefined' && v instanceof WebAssemblyModule)
return { __soie_w__: 'WasmModule', b: v._bytes };
if (typeof WebAssemblyMemory !== 'undefined' && v instanceof WebAssemblyMemory) {
if (!v._shared)
throw new DOMException('Cannot clone non-shared WebAssembly.Memory', 'DataCloneError');
return { __soie_w__: 'WasmMemory', sab: v.buffer, max: v._max };
}
if (seen.has(v))
return seen.get(v);
if (v instanceof Map) {
const out = { __soie_w__: 'Map', e: [] };
seen.set(v, out);
for (const [k, val] of v.entries())
out.e.push([
encodeTransferData(k, portMap, seen),
encodeTransferData(val, portMap, seen),
]);
return out;
}
if (v instanceof Set) {
const out = { __soie_w__: 'Set', v: [] };
seen.set(v, out);
for (const val of v.values())
out.v.push(encodeTransferData(val, portMap, seen));
return out;
}
if (v instanceof Error) {
const out = {
__soie_w__: 'Error',
name: v.name || 'Error',
message: v.message || '',
stack: v.stack,
isDom: typeof DOMException !== 'undefined' && v instanceof DOMException,
props: null,
};
seen.set(v, out);
const ks = Object.keys(v);
if (ks.length) {
out.props = {};
for (const k of ks)
out.props[k] = encodeTransferData(v[k], portMap, seen);
}
return out;
}
if (Array.isArray(v)) {
const out = new Array(v.length);
seen.set(v, out);
for (let i = 0; i < v.length; i++)
out[i] = encodeTransferData(v[i], portMap, seen);
return out;
}
const out = {};
seen.set(v, out);
for (const k of Object.keys(v))
out[k] = encodeTransferData(v[k], portMap, seen);
return out;
}

function decodeTransferData(v, byId, seen = new WeakMap()) {
if (v === null || typeof v !== 'object')
return v;
if (v instanceof ArrayBuffer || (typeof SharedArrayBuffer === 'function' && v instanceof SharedArrayBuffer) || ArrayBuffer.isView(v) || v instanceof Date)
return v;
if (seen.has(v))
return seen.get(v);
if (Object.prototype.hasOwnProperty.call(v, '__soie_w__')) {
const tag = v.__soie_w__;
if (tag === 'port')
return byId && byId.has(v.id) ? byId.get(v.id) : null;
if (tag === 'DataView') {
const dv = new DataView(v.b, v.o, v.l);
seen.set(v, dv);
return dv;
}
if (tag === 'RegExp') {
const r = new RegExp(v.s, v.f);
seen.set(v, r);
return r;
}
if (tag === 'File') {
const f = new File([v.b || new Uint8Array(0)], v.n || '', { type: v.t || '', lastModified: v.m || 0 });
seen.set(v, f);
return f;
}
if (tag === 'Blob') {
const bl = new Blob([v.b || new Uint8Array(0)], { type: v.t || '' });
seen.set(v, bl);
return bl;
}
if (tag === 'WasmModule') {
const wm = new WebAssemblyModule(v.b);
seen.set(v, wm);
return wm;
}
if (tag === 'WasmMemory') {
const mem = new WebAssemblyMemory({ _sab: v.sab, maximum: v.max, shared: true });
seen.set(v, mem);
return mem;
}
if (tag === 'Map') {
const m = new Map();
seen.set(v, m);
for (const [k, val] of v.e)
m.set(decodeTransferData(k, byId, seen),
decodeTransferData(val, byId, seen));
return m;
}
if (tag === 'Set') {
const s = new Set();
seen.set(v, s);
for (const val of v.v)
s.add(decodeTransferData(val, byId, seen));
return s;
}
if (tag === 'Error') {
const e = v.isDom && typeof DOMException !== 'undefined' ?
new DOMException(v.message, v.name) :
new (_wireErrCtors[v.name] || Error)(v.message);
if (!v.isDom && v.name && e.name !== v.name)
e.name = v.name;
if (v.stack !== undefined)
e.stack = v.stack;
seen.set(v, e);
if (v.props) {
for (const k of Object.keys(v.props))
e[k] = decodeTransferData(v.props[k], byId, seen);
}
return e;
}
}
if (Array.isArray(v)) {
seen.set(v, v);
for (let i = 0; i < v.length; i++)
v[i] = decodeTransferData(v[i], byId, seen);
return v;
}
seen.set(v, v);
for (const k of Object.keys(v))
v[k] = decodeTransferData(v[k], byId, seen);
return v;
}

function extractTransferPorts(transfer, forWorker = false, portMap = null) {
	const ids = [];
	const pairFn = forWorker ? api.wportPair : api.portPair;
	if (!transfer || typeof transfer[Symbol.iterator] !== 'function')
		return ids;
	for (const item of transfer) {
		if (!(item instanceof MessagePort) || item._closed)
			continue;
		if (item._xid) {
			const id = item._xid;
			localPorts.delete(id);
			item._xid = 0;
			item._closed = true;
			item._queue = [];
			ids.push(id);
			if (portMap) portMap.set(item, id);
		} else if (item._other && pairFn) {
			const pair = pairFn();
			if (!pair)
				continue;
			const peer = item._other;
			const [id1, id2] = pair;
			peer._other = null;
			peer._xid = id1;
			localPorts.set(id1, peer);
			const pending = item._queue.splice(0);
			item._other = null;
			item._xid = 0;
			item._closed = true;
			ids.push(id2);
			if (portMap) portMap.set(item, id2);
			for (const qm of pending) {
				const subMap = new Map();
				const subIds = extractTransferPorts(qm.ports, forWorker, subMap);
				const subData = encodeTransferData(qm.data, subMap);
				api.portPost(id1, subData, subIds);
			}
		}
	}
	return ids;
}

function crossOriginError(prop) {
	return new DOMException('Blocked a frame from accessing a ' +
		'cross-origin frame.' + (prop !== undefined ?
		' [' + String(prop) + ']' : ''), 'SecurityError');
}

const proxyNoop = function () {};
natives.add(proxyNoop);
const XORIGIN_KEYS = ['window', 'self', 'location', 'close', 'closed',
	'focus', 'blur', 'frames', 'length', 'top', 'opener', 'parent',
	'postMessage'];

function windowProxyFor(winId) {
	if (!winId)
		return null;
	if (winId === myWinId)
		return g;
	let proxy = winProxies.get(winId);
	if (proxy)
		return proxy;
	const postMessage = function postMessage(data, targetOrigin, transfer) {
		const [to, xfer] = parsePostArgs(targetOrigin, transfer);
		const pids = extractTransferPorts(xfer);
		if (api.framePost)
			api.framePost(winId, data, to, pids);
	};
	natives.add(postMessage);
	const locStub = Object.create(null);
	Object.defineProperties(locStub, {
		href: {
			get() { throw crossOriginError('location.href'); },
			set() {},
			configurable: true,
		},
		replace: { value: proxyNoop, configurable: true },
		assign: { value: proxyNoop, configurable: true },
		toString: {
			value() { throw crossOriginError('location.toString'); },
			configurable: true,
		},
	});
	const getVal = (p) => {
		if (p === 'window' || p === 'self' || p === 'frames')
			return proxy;
		if (p === 'postMessage')
			return postMessage;
		if (p === 'closed')
			return api.frameClosed ? api.frameClosed(winId) : false;
		if (p === 'length')
			return api.frameCount ? api.frameCount(winId) : 0;
		if (p === 'parent') {
			const pid = api.frameLookup ?
				api.frameLookup(winId, '__parent__', -1) : 0;
			return pid ? windowProxyFor(pid) : proxy;
		}
		if (p === 'top') {
			const tid = api.frameLookup ?
				api.frameLookup(winId, '__top__', -1) : 0;
			return tid ? windowProxyFor(tid) : proxy;
		}
		if (p === 'opener')
			return null;
		if (p === 'location')
			return locStub;
		if (p === 'close')
			return () => { if (api.winClose) api.winClose(winId); };
		if (p === 'focus' || p === 'blur')
			return proxyNoop;
		return undefined;
	};
	const target = Object.create(null);
	proxy = new Proxy(target, {
		get(t, p) {
			if (XORIGIN_KEYS.includes(p))
				return getVal(p);
			if (p === Symbol.toStringTag)
				return 'Window';
			if (p === 'then' || typeof p === 'symbol')
				return undefined;
			if (typeof p === 'string' && api.frameLookup) {
				if (/^\d+$/.test(p)) {
					const cid = api.frameLookup(winId, null, +p);
					return cid ? windowProxyFor(cid) : undefined;
				}
				const cid = api.frameLookup(winId, p, -1);
				if (cid)
					return windowProxyFor(cid);
			}
			throw crossOriginError(p);
		},
		set(t, p) {
			if (p === 'location')
				return true;
			throw crossOriginError(p);
		},
		has(t, p) {
			if (XORIGIN_KEYS.includes(p))
				return true;
			if (typeof p === 'string' && api.frameLookup) {
				if (/^\d+$/.test(p))
					return !!api.frameLookup(winId, null, +p);
				return !!api.frameLookup(winId, p, -1);
			}
			return false;
		},
		ownKeys() {
			const k = XORIGIN_KEYS.slice();
			const n = api.frameCount ? api.frameCount(winId) : 0;
			for (let i = 0; i < n; i++)
				k.push(String(i));
			return k;
		},
		getOwnPropertyDescriptor(t, p) {
			if (XORIGIN_KEYS.includes(p))
				return { configurable: true, enumerable: false,
					writable: p === 'location', value: getVal(p) };
			if (typeof p === 'string' && /^\d+$/.test(p) && api.frameLookup) {
				const cid = api.frameLookup(winId, null, +p);
				if (cid)
					return { configurable: true, enumerable: true,
						writable: false, value: windowProxyFor(cid) };
			}
			return undefined;
		},
	});
	winProxies.set(winId, proxy);
	return proxy;
}

/* Same-origin blank / about:blank / javascript: iframes (used by
 * reCAPTCHA/BotGuard sandboxes for clean built-ins and document access) */
const blankFrames = new WeakMap();
function isBlankIframe(el) {
	if (api.getAttr(el, 'srcdoc') !== null)
		return false;
	const raw = api.getAttr(el, 'src');
	if (raw === null)
		return true;
	const s = raw.trim().toLowerCase();
	return s === '' || s === 'about:blank' ||
		s.startsWith('about:blank?') || s.startsWith('about:blank#') ||
		s.startsWith('javascript:');
}

function runBlankScript(doc, el) {
	if (!doc || !doc._view || el._blankRan)
		return;
	if (api.type(el) !== S_EL || api.name(el) !== 'script')
		return;
	el._blankRan = true;
	if (api.getAttr(el, 'src') !== null)
		return;
	const code = textOf(el);
	if (!code)
		return;
	const win = doc._view;
	try {
		const fn = new FunctionNative('window', 'self', 'document', 'parent',
			'top', 'frames', 'frameElement', 'location', code);
		fn.call(win, win, win, doc, g, g.top, win, win.frameElement,
			win.location);
	} catch (e) {
		report(e);
	}
}

function flushBlankDoc(doc) {
	const html = doc._blankBuf || '';
	doc._blankBuf = '';
	if (!html)
		return;
	const parsed = api.newDocument(html);
	for (let k; (k = api.first(doc)); )
		api.remove(k);
	for (let k; (k = api.first(parsed)); ) {
		api.adopt(doc, k);
		api.insert(doc, k, null);
	}
	for (const sc of query(doc, 'script', 0))
		runBlankScript(doc, sc);
}

function blankFrameFor(el) {
	let bf = blankFrames.get(el);
	if (bf)
		return bf;
	const doc = api.newDocument('<!DOCTYPE html><html><head></head><body></body></html>');
	const evTarget = new EventTarget();
	const own = Object.create(null);
	const loc = {
		get href() { return 'about:blank'; },
		set href(v) { el.src = String(v); },
		assign(v) { el.src = String(v); },
		replace(v) { el.src = String(v); },
		reload() {},
		toString() { return 'about:blank'; },
		get origin() { return location.origin; },
		get protocol() { return 'about:'; },
		get host() { return ''; },
		get hostname() { return ''; },
		get port() { return ''; },
		get pathname() { return 'blank'; },
		get search() { return ''; },
		get hash() { return ''; },
		get ancestorOrigins() { return list([location.origin]); },
	};
	const postMessage = function postMessage(data, targetOrigin, transfer) {
		const [to, xfer] = parsePostArgs(targetOrigin, transfer);
		if (to !== '*' && to !== '/' && to !== location.origin) {
			try {
				if (new URL(to).origin !== location.origin)
					return;
			} catch (e) {
				return;
			}
		}
		const ports = [];
		if (xfer && typeof xfer[Symbol.iterator] === 'function') {
			for (const item of xfer)
				if (item instanceof MessagePort)
					ports.push(item);
		}
		addTimer(() => dispatch(evTarget, new MessageEvent('message', {
			data, origin: location.origin, source: g, ports,
		})), 0, [], false);
	};
	natives.add(postMessage);
	const addEL = EventTarget.prototype.addEventListener.bind(evTarget);
	const remEL = EventTarget.prototype.removeEventListener.bind(evTarget);
	const dispEL = EventTarget.prototype.dispatchEvent.bind(evTarget);
	const evalFn = function (x) {
		return typeof x === 'string' ? (0, evalNative)(x) : x;
	};
	natives.add(evalFn);
	let win;
	const resolveProp = (t, p) => {
		if (p === 'window' || p === 'self' || p === 'frames' ||
		    p === 'globalThis')
			return win;
		if (p === 'document')
			return doc;
		if (p === 'parent')
			return g;
		if (p === 'top')
			return g.top;
		if (p === 'opener')
			return null;
		if (p === 'frameElement')
			return el;
		if (p === 'closed')
			return !el.isConnected;
		if (p === 'length')
			return 0;
		if (p === 'name')
			return el.getAttribute('name') || '';
		if (p === 'location')
			return loc;
		if (p === 'origin')
			return location.origin;
		if (p === 'postMessage')
			return postMessage;
		if (p === 'addEventListener')
			return addEL;
		if (p === 'removeEventListener')
			return remEL;
		if (p === 'dispatchEvent')
			return dispEL;
		if (p === 'eval')
			return evalFn;
		if (p === 'Function')
			return FunctionNative;
		if (p === Symbol.toStringTag)
			return 'Window';
		if (Object.prototype.hasOwnProperty.call(t, p))
			return t[p];
		return g[p];
	};
	win = new Proxy(own, {
		get(t, p) { return resolveProp(t, p); },
		set(t, p, v) {
			if (p === 'location') {
				el.src = String(v);
				return true;
			}
			if (p === 'name') {
				el.setAttribute('name', String(v));
				return true;
			}
			if (typeof p === 'string' && p.startsWith('on')) {
				(evTarget[HANDLERS] || (evTarget[HANDLERS] =
					Object.create(null)))[p.slice(2)] =
					typeof v === 'function' ? v : null;
				return true;
			}
			t[p] = v;
			return true;
		},
		has(t, p) {
			return p in t || p in g || XORIGIN_KEYS.includes(p);
		},
		deleteProperty(t, p) {
			delete t[p];
			return true;
		},
	});
	doc._view = win;
	doc._blankOpen = false;
	doc._blankBuf = '';
	bf = { win, doc };
	blankFrames.set(el, bf);
	return bf;
}

/* MessageChannel: supports both same-context ports and cross-frame transfer */
class MessagePort extends EventTarget {
	constructor() {
		super();
		this._other = null;
		this._xid = 0;
		this._closed = false;
		this._started = false;
		this._queue = [];
		this._sched = false;
	}
	postMessage(data, transfer) {
		if (this._closed)
			return;
		const xfer = transfer && !Array.isArray(transfer) &&
			typeof transfer === 'object' && 'transfer' in transfer ?
			transfer.transfer : transfer;
		if (this._xid) {
			const forWorker = !!(this._xid & 0x40000000);
			const portMap = new Map();
			const pids = extractTransferPorts(xfer, forWorker, portMap);
			const payload = encodeTransferData(data, portMap);
			api.portPost(this._xid, payload, pids);
			return;
		}
		const to = this._other;
		if (!to)
			return;
		const ports = [];
		if (xfer && typeof xfer[Symbol.iterator] === 'function') {
			for (const item of xfer)
				if (item instanceof MessagePort)
					ports.push(item);
		}
		to._queue.push({ data, ports });
		to._flush();
	}
	_flush() {
		if (this._sched || !this._started || !this._queue.length)
			return;
		this._sched = true;
		addTimer(() => {
			this._sched = false;
			let n = 0;
			while (this._queue.length && this._started && !this._closed && n < 64) {
				const item = this._queue.shift();
				n++;
				dispatch(this, new MessageEvent('message', {
					data: item.data,
					ports: item.ports || [],
				}));
			}
			if (this._queue.length && this._started && !this._closed)
				this._flush();
		}, 0, [], false);
	}
	start() {
		this._started = true;
		this._flush();
	}
	close() {
		this._closed = true;
		if (this._xid) {
			localPorts.delete(this._xid);
			if (api.portClose)
				api.portClose(this._xid);
			this._xid = 0;
		}
		if (this._other)
			this._other._other = null;
		this._other = null;
		this._queue = [];
	}
	get onmessage() {
		return (this[HANDLERS] && this[HANDLERS].message) || null;
	}
	set onmessage(fn) {
		(this[HANDLERS] || (this[HANDLERS] = Object.create(null)))
			.message = typeof fn === 'function' ? fn : null;
		this.start();
	}
}

class MessageChannel {
	constructor() {
		this.port1 = new MessagePort();
		this.port2 = new MessagePort();
		this.port1._other = this.port2;
		this.port2._other = this.port1;
	}
}

/* Cross-frame message delivery from C (script.c post_message) */
api.frameMessage = function (portId, sourceWin, sourceEl, origin, data, portIds) {
	if (api.names)
		api.names();
	const ports = [];
	const byId = new Map();
	if (portIds && portIds.length) {
		for (const pid of portIds) {
			const p = new MessagePort();
			p._xid = pid;
			localPorts.set(pid, p);
			ports.push(p);
			byId.set(pid, p);
		}
	}
	data = decodeTransferData(data, byId);
	if (portId) {
		const port = localPorts.get(portId);
		if (!port || port._closed)
			return;
		port._queue.push({ data, ports });
		port._flush();
		return;
	}
	let src = null;
	if (sourceEl && api.type(sourceEl) === S_EL && api.name(sourceEl) === 'iframe')
		src = sourceEl.contentWindow;
	if (!src && sourceWin)
		src = windowProxyFor(sourceWin);
	dispatch(g, new MessageEvent('message', {
		data,
		origin: origin || '',
		source: src,
		ports,
	}));
};

/* Window events whose handlers are <body> attributes */
const BODY_WINDOW = /^(load|unload|beforeunload|resize|scroll|error|message|popstate|hashchange|focus|blur|online|offline|pageshow|pagehide|storage)$/;

/* The handler of an on* attribute or property, as a function. */
function handlerOf(target, type) {
	const h = target[HANDLERS] && target[HANDLERS][type];
	if (h !== undefined)
		return h;
	let el = null;
	if (target === g)
		el = BODY_WINDOW.test(type) && document ? document.body : null;
	else if (target instanceof Element)
		el = target;
	const src = el && el.getAttribute && el.getAttribute('on' + type);
	if (!src)
		return null;
	const cache = el._onsrc || (el._onsrc = Object.create(null));
	if (cache[type] && cache[type].src === src)
		return cache[type].fn;
	let fn = null;
	/* an inline handler: by the page's CSP (script-src-attr) */
	if (api.csp(1, null, src))
		try {
			fn = new FunctionNative('event', src);
		} catch (e) {
			report(e);
		}
	cache[type] = { src, fn };
	return fn;
}

/* The listeners of node for ev: the capturing ones, or the others
 * (the handler first) */
function setCurrentTarget(ev, node) {
	const d = Object.getOwnPropertyDescriptor(ev, 'currentTarget');
	if (d && !d.writable && !d.set) {
		if (d.configurable)
			Object.defineProperty(ev, 'currentTarget', {
				value: node, writable: true, configurable: true, enumerable: true,
			});
	} else {
		ev.currentTarget = node;
	}
}
function invoke(node, ev, phase, capture) {
	setCurrentTarget(ev, node);
	ev.eventPhase = phase;
	if (!capture) {
		const h = handlerOf(node, ev.type);
		if (typeof h === 'function') {
			try {
				const r = h.call(node, ev);
				if (r === false)
					ev.preventDefault();
			} catch (e) {
				report(e);
			}
			if (ev._stopNow)
				return;
		}
	}
	const m = node[LISTENERS];
	if (!m || !m[ev.type])
		return;
	for (const l of m[ev.type].slice()) {
		if (l.removed || l.capture !== capture)
			continue;
		if (l.once)
			node.removeEventListener(ev.type, l.fn, l.capture);
		ev._passive = l.passive;
		try {
			if (typeof l.fn === 'function')
				l.fn.call(node, ev);
			else if (l.fn && typeof l.fn.handleEvent === 'function')
				l.fn.handleEvent(ev);
		} catch (e) {
			report(e);
		}
		ev._passive = false;
		if (ev._stopNow)
			break;
	}
}

/* Shadow trees and events (DOM 2.5, 4.8) */
function rootOf(n) {
	for (let p; (p = api.parent(n)); )
		n = p;
	return n;
}
/* a as listeners at b see it: the host of the outermost shadow tree
 * of a's that b is not in (DOM "retarget") */
function retarget(a, b) {
	for (;;) {
		if (!(a instanceof Node))
			return a;
		const r = rootOf(a);
		if (!(r instanceof ShadowRoot))
			return a;
		for (let n = b instanceof Node ? b : null; n;
		     n = api.parent(n) || api.host(n))
			if (n === r)
				return a;
		a = api.host(r);
	}
}

/*
 * The path of an event: up from its target through the slots that show
 * slotted nodes, from a shadow root to its host if the event is
 * composed or did not start in that tree, then the window. Listeners
 * outside a shadow tree see the host as target: at[i] is the target at
 * path[i] when it changes there (at target phase), else null; at stays
 * null on a path that crosses no shadow boundary. closed[i]: 1 a
 * closed root, 2 a slot of a closed tree, for composedPath(). Both in
 * evPaths, not on the event: a page would read closed trees there.
 */
const evPaths = new WeakMap();
/*
 * An element scrolled by a script: x or y null keeps that axis. Its
 * scroll event comes in a task, one for all the changes made until
 * then, as the rendering step sends it in browsers.
 */
const scrolled = new Set();
function scrollElement(el, x, y) {
	const s = api.scrollInfo(el);
	if (!s)
		return;
	api.scrollElement(el, x === null ? s[0] : x, y === null ? s[1] : y);
	const t = api.scrollInfo(el);
	if (!t || (t[0] === s[0] && t[1] === s[1]))
		return;
	if (!scrolled.size)
		addTimer(() => {
			const all = [...scrolled];
			scrolled.clear();
			for (const e of all)
				dispatch(e, new Event('scroll'));
		}, 0, [], false);
	scrolled.add(el);
}

function dispatch(target, ev) {
	const path = [target], rel = ev.relatedTarget;
	/* a relatedTarget in a shadow tree: retargeted as target is */
	const inner = rel instanceof Node && rootOf(rel) instanceof ShadowRoot;
	let at = null, closed = null;
	/* the path so far, before the first shadow boundary: no change
	 * of target, a closed root at most */
	const cross = () => {
		if (at)
			return;
		at = path.map((x, i) => i ? null : x);
		closed = path.map((x) => x instanceof ShadowRoot &&
			!api.shadowOpen(x) ? 1 : 0);
	};
	if (target instanceof Node) {
		let depth = 0;	/* trees entered through slots */
		let moved = false;	/* out of the target's tree */
		for (let n = target, p; (p = api.up(n)); n = p) {
			let t = null, c = 0;
			if (n instanceof ShadowRoot) {
				cross();
				if (depth)
					depth--;
				else if ((!ev.composed && !moved) ||
				    (rel instanceof Node &&
				     retarget(rel, p) === p))
					break;	/* its target's root, or a
						 * move inside p (or from
						 * p itself) */
				else
					t = p, moved = true;
			} else if (p instanceof SLOT &&
			    api.parent(n) !== p) {
				cross();
				depth++;
				if (!api.shadowOpen(rootOf(p)))
					c = 2;
			}
			path.push(p);
			if (at) {
				at.push(t);
				closed.push(c || (p instanceof ShadowRoot &&
					!api.shadowOpen(p) ? 1 : 0));
			}
		}
		if (path[path.length - 1] === document && ev.type !== 'load') {
			path.push(g);
			if (at) {
				at.push(null);
				closed.push(0);
			}
		}
	}
	evPaths.set(ev, { path, closed });
	ev._stop = ev._stopNow = false;
	/* a move inside one element's shadow tree: not for it */
	if (inner && rel !== target && retarget(rel, target) === target)
		path.length = 0;
	const rels = inner ? path.map((x) => retarget(rel, x)) : null;
	let tg = target;
	const step = (i, capture) => {
		let ph = Event.AT_TARGET;
		if (!at) {
			if (i)
				ph = capture ? Event.CAPTURING_PHASE :
					Event.BUBBLING_PHASE;
		} else {
			tg = null;
			for (let j = i; !tg; j--)
				tg = at[j];
			if (!at[i])
				ph = capture ? Event.CAPTURING_PHASE :
					Event.BUBBLING_PHASE;
		}
		if (!capture && ph !== Event.AT_TARGET && !ev.bubbles)
			return;
		ev.target = tg;
		if (rels)
			ev.relatedTarget = rels[i];
		invoke(path[i], ev, ph, capture);
	};
	for (let i = path.length - 1; i >= 0 && !ev._stop; i--)
		step(i, true);
	for (let i = 0; i < path.length && !ev._stop; i++)
		step(i, false);
	setCurrentTarget(ev, null);
	ev.eventPhase = 0;
	ev.target = target;
	/* after: no node of a shadow tree the event did not get out of */
	if (at) {
		for (let j = at.length - 1; j >= 0; j--)
			if (at[j]) {
				ev.target = at[j];
				break;
			}
		if (rootOf(ev.target) instanceof ShadowRoot)
			ev.target = null;
	}
	if (inner) {
		const r = path.length ? rels[path.length - 1] : rel;
		ev.relatedTarget = rootOf(r) instanceof ShadowRoot ? null : r;
	}
	evPaths.delete(ev);
	return !ev.defaultPrevented;
}

/* Event.composedPath() (DOM 2.9): from the current target, what it
 * may see of the path; nothing once dispatched */
function composedPath(ev) {
	const p = evPaths.get(ev), cur = ev.currentTarget;
	if (!p || !cur)
		return [];
	const path = p.path, closed = p.closed;
	if (!closed)
		return path.slice();
	let i = path.length - 1, level = 0;
	for (; i >= 0; i--) {
		if (closed[i] === 1)
			level++;
		if (path[i] === cur)
			break;
		if (closed[i] === 2)
			level--;
	}
	const out = [cur], ci = i;
	let lv = level, max = level;
	for (i = ci - 1; i >= 0; i--) {
		if (closed[i] === 1)
			lv++;
		if (lv <= max)
			out.unshift(path[i]);
		if (closed[i] === 2 && --lv < max)
			max = lv;
	}
	lv = max = level;
	for (i = ci + 1; i < path.length; i++) {
		if (closed[i] === 2)
			lv++;
		if (lv <= max)
			out.push(path[i]);
		if (closed[i] === 1 && --lv < max)
			max = lv;
	}
	return out;
}

/* Events from the host: dispatch(target or null, type, init) */
const MOUSE = /^(click|dblclick|mouse(down|up|move|over|out|enter|leave)|contextmenu|auxclick)$/;
const POINTER = /^pointer/;
const MOVE = /^(mouse|pointer)move$/;
const NO_BUBBLE = /^(focus|blur|load|unload|error|abort|scroll|resize|mouseenter|mouseleave|pointerenter|pointerleave|loadstart|loadend|progress|play|pause|playing|ended|timeupdate|durationchange|volumechange|loadeddata|loadedmetadata|canplay|canplaythrough|seeking|seeked|waiting|emptied|ratechange|invalid|toggle)$/;
const NOT_CANCELABLE = /^(input|change|focus|blur|focusin|focusout|load|unload|error|scroll|resize|mouseenter|mouseleave|DOMContentLoaded|readystatechange|keyup|play|pause|ended|timeupdate)$/;
/* UI events, out of shadow trees to their hosts (UI Events, composed) */
const COMPOSED = /^(click|dblclick|auxclick|contextmenu|mouse(down|up|move|over|out)|pointer(down|up|move|over|out|cancel)|wheel|key(down|up|press)|beforeinput|input|focus|blur|focusin|focusout|touch(start|end|move|cancel)|composition(start|update|end))$/;
api.dispatch = function (target, type, init) {
	if (api.names)
		api.names();
	animationCheck();
	let t = target || g;
	if (type === '__soie_hist' && !target) {
		if (init.key === 'back' && stateIndex > 0) { history.back(); return true; }
		if (init.key === 'fwd' && stateIndex + 1 < states.length) { history.forward(); return true; }
		return false;
	}
	if (type === 'visibilitychange' && !target) {
		pageHidden = init.key === 'hidden';
		hiddenTick = 0;
		if (!document)
			return false;
		t = document;
	}
	const opts = { bubbles: !NO_BUBBLE.test(type) || (type === 'scroll' &&
		t === document), cancelable: !NOT_CANCELABLE.test(type),
		composed: COMPOSED.test(type),
		clientX: init.clientX, clientY: init.clientY,
		/* a move's init.button is the buttons held (the host's) */
		button: type === 'contextmenu' ? 2 : (MOVE.test(type) ? 0 : init.button),
		buttons: MOVE.test(type) ? init.button :
			/down$/.test(type) ? 1 : 0,
		shiftKey: !!(init.mods & 1), ctrlKey: !!(init.mods & 2),
		altKey: !!(init.mods & 4), metaKey: !!(init.mods & 8),
		key: init.key, detail: 1, view: g };
	let ev;
	if (type === 'readystatechange' && t === document) {
		readyState = 'interactive';
		document.forms;		/* the parsed forms' controls by name */
	} else if (type === 'load' && !target) {
		for (const el of query(document, 'link', 0))
			linkLoad(el, true);
		readyState = 'complete';
		dispatch(document, new Event('readystatechange'));
	}
	if (MOUSE.test(type))
		ev = new MouseEvent(type, opts);
	else if (POINTER.test(type))
		ev = new PointerEvent(type, opts);
	else if (type === 'wheel')
		ev = new WheelEvent(type, opts);
	else if (/^key/.test(type))
		ev = new KeyboardEvent(type, opts);
	else if (/^focus|^blur/.test(type))
		ev = new FocusEvent(type, opts);
	else if (type === 'input' || type === 'beforeinput')
		ev = new InputEvent(type, Object.assign(opts, {
			inputType: init.key === 'Backspace' ? 'deleteContentBackward' :
				init.key === 'Delete' ? 'deleteContentForward' :
				init.key === 'Enter' ? 'insertLineBreak' : 'insertText',
			data: init.key && init.key !== 'Backspace' && init.key !== 'Delete' && init.key !== 'Enter' ? init.key : null,
		}));
	else if (type === 'paste' || type === 'cut' || type === 'copy') {
		const dt = new DataTransfer();
		if (type === 'paste' && init.key)
			dt.setData('text/plain', String(init.key));
		ev = new ClipboardEvent(type, Object.assign(opts, { clipboardData: dt }));
	}
	else if (type === 'submit')
		ev = new SubmitEvent(type, opts);
	else if (/^(drag(enter|over|leave|start|end)?|drop)$/.test(type)) {
		const dt = new DataTransfer();
		const rf = api.readFile ? api.readFile(null) : null;
		if (rf && rf.bytes)
			dt.items.add(new File([rf.bytes], rf.name, { type: rf.type, lastModified: rf.lastModified }));
		ev = new DragEvent(type, Object.assign(opts, { dataTransfer: dt }));
	}
	else
		ev = new Event(type, opts);
	ev.isTrusted = true;
	if (type === 'focus' && t instanceof Element)
		activeElement = t;
	if (type === 'blur' && t === activeElement)
		activeElement = null;
	if (type === 'mousedown' && t instanceof Element && _openPopovers.length)
		_popoverLightDismiss(t);
	const ok = dispatch(t, ev);
	if (ok && type === 'keydown' && ev.key === 'Escape' && _openPopovers.length)
		_popoverEscapeDismiss();
	if (type === 'resize' && !target && typeof visualViewport !== 'undefined')
		dispatch(visualViewport, new Event('resize'));
	if (ok && t instanceof Element && t.isContentEditable) {
		const ce = _ceHost(t);
		if (ce) {
			if (type === 'mousedown')
				_ceHitPoint(ce, t, opts.clientX, opts.clientY, opts.shiftKey);
			else if (type === 'keydown')
				_ceKeyDefault(ce, ev);
			else if (type === 'paste' && init.key)
				_ceApplyEdit(ce, 'insertFromPaste', String(init.key));
			else if (type === 'cut')
				_ceApplyEdit(ce, 'deleteByCut', null);
		}
	}
	/* a link saved here: the host does not follow it */
	if (ok && type === 'click' && t instanceof Element &&
	    activation(t, true))
		return true;
	return !ok;
};

/* <a download> to bytes the page holds (blob:, data:): the host cannot
 * fetch them, they go to it here; true when saved */
function saveLink(a) {
	const name = a.getAttribute('download');
	const url = a.href;

	if (name === null || !/^(blob|data):/i.test(url))
		return false;
	const b = localURL(url);
	if (!b)
		return false;
	const f = /^blob:/i.test(url) && objectURLs.get(url.replace(/#.*/, ''));
	api.download(url, name || (f instanceof File ? f.name : ''),
		b.type, b.body);
	return true;
}

/* Default actions the host does not know: scripts' own, after a
 * click on these elements. host: the host does the navigation. True
 * when the link was saved here (the host does not follow it). */
function activation(el, host) {
	/* the event's way: a link or a button around a slot that shows
	 * el, or around the host of el's shadow tree */
	for (let n = el; n; n = api.up(n)) {
		if (n instanceof ShadowRoot)
			continue;
		if (!(n instanceof Element))
			break;
		const tag = n.localName;
		if (tag === 'label' && n.control && n.control !== el) {
			n.control.click();
			return;
		}
		if (n.namespaceURI !== NS_URI[NS_HTML])
			continue;
		if (tag === 'a' && n.hasAttribute('href')) {
			/* a javascript: link runs here on the user's click
			 * too: the host follows no such address */
			const h = n.getAttribute('href');
			if (/^\s*javascript:/i.test(h)) {
				if (api.csp(1, null, h))
					try {
						(0, evalNative)(
							decodeURIComponent(h.replace(
							/^\s*javascript:/i, '')));
					} catch (e) {
						report(e);
					}
			}
			else if (saveLink(n))
				return true;
			else if (!host)
				api.navigate(n.href, newWindow(n.target) ?
					2 : false);
			return;
		}
		if ((tag === 'button' || (tag === 'input' &&
		     /^(button|submit|reset|image)$/i.test(n.type))) && !n.disabled) {
			const pt = n.popoverTargetElement;
			if (pt && pt instanceof HTMLElement && pt.popover !== null) {
				const act = n.popoverTargetAction;
				try {
					if (act === 'show') {
						if (!api.popoverOpen(pt))
							pt.showPopover();
					} else if (act === 'hide') {
						if (api.popoverOpen(pt))
							pt.hidePopover();
					} else {
						pt.togglePopover();
					}
				} catch (e) {}
				return;
			}
		}
		if ((tag === 'button' && (n.type === 'submit')) ||
		    (tag === 'input' && (n.type === 'submit' ||
		     n.type === 'image'))) {
			if (!host && n.form)
				n.form.requestSubmit(n);
			return;
		}
	}
}

/* Script elements inserted by scripts: inline ones ran at once, the
 * external ones run from a task, as async scripts do */
api.later = function (el) {
	addTimer(() => api.runScript(el), 0, [], false);
};

/* Timers */
/* A page out of sight (a tab behind another): its timers at most once
 * a second, no animation frames, as browsers do; the host tells it by
 * a visibilitychange whose key is "hidden" or "visible" */
let pageHidden = false, hiddenTick = 0;
const start = api.now();
const timers = new Map();
let timerId = 0;

function addTimer(fn, delay, args, repeat) {
	const id = ++timerId;
	delay = Math.max(0, +delay || 0);
	timers.set(id, { fn, args, due: api.now() + delay,
		every: repeat ? Math.max(delay, 4) : -1 });
	return id;
}

/*
 * Animations do not run here: one that begins has ended. The engine
 * says which elements got an animation-name at the last styling;
 * each animation of theirs gets its animationstart, and its
 * animationend unless it loops for ever (scripts wait for it to take
 * a loader or a class away). Asked a moment after the document
 * changed, once the host styled it again.
 */
let animGen = -1, animTimer = 0;
function animationEvents() {
	animTimer = 0;
	if (api.worker || !api.animations || !document.documentElement)
		return;
	/* the styles of the document as it is now, first */
	getComputedStyle(document.documentElement).getPropertyValue('display');
	for (const el of api.animations()) {
		const cs = getComputedStyle(el);
		const names = cs.getPropertyValue('animation-name').split(',');
		const counts = cs.getPropertyValue('animation-iteration-count')
			.split(',');
		names.forEach((raw, i) => {
			const name = raw.trim().replace(/^["']|["']$/g, '');
			if (!name || name === 'none')
				return;
			const init = { animationName: name, bubbles: true,
				cancelable: false };
			dispatch(el, new AnimationEvent('animationstart', init));
			if ((counts[i % counts.length] || '').trim() !== 'infinite')
				dispatch(el, new AnimationEvent('animationend', init));
		});
	}
	if (transEls.size)
		scheduleTransitionEnd();
}
const transEls = new Set();
const transSig = new WeakMap();
let transTimer = 0;
function transState(el) {
	const cs = getComputedStyle(el);
	return (el.getAttribute('class') || '') + '\0' +
		(el.getAttribute('style') || '') + '\0' +
		cs.getPropertyValue('opacity') + '\0' +
		cs.getPropertyValue('transform') + '\0' +
		cs.getPropertyValue('visibility');
}
function hasTransListener(el) {
	const m = el[LISTENERS];
	return !!(m && m.transitionend && m.transitionend.length);
}
function scheduleTransitionEnd() {
	if (api.worker || transTimer || !transEls.size)
		return;
	transTimer = addTimer(() => {
		transTimer = 0;
		if (!document.documentElement)
			return;
		getComputedStyle(document.documentElement).getPropertyValue('display');
		for (const el of Array.from(transEls)) {
			if (!hasTransListener(el)) {
				transEls.delete(el);
				transSig.delete(el);
				continue;
			}
			if (!el.isConnected)
				continue;
			const prev = transSig.get(el);
			const cur = transState(el);
			if (prev === null || prev !== cur) {
				transSig.set(el, cur);
				dispatch(el, new TransitionEvent('transitionend', {
					propertyName: 'opacity',
					elapsedTime: 0,
					bubbles: true,
					cancelable: false,
				}));
				if (el.isConnected && hasTransListener(el) &&
				    transSig.get(el) !== null)
					transSig.set(el, transState(el));
			}
		}
	}, 30, [], false);
}
function animationCheck() {
	/* not in a worker: no document there */
	if (api.worker || !api.animations || animTimer ||
	    api.gen() === animGen)
		return;
	animGen = api.gen();
	animTimer = addTimer(() => {
		animationEvents();
		animationCheck();
	}, 30, [], false);
}

api.tick = function () {
	const now = api.now();
	if (pageHidden) {
		if (now - hiddenTick < 1000)
			return;
		hiddenTick = now;
	}
	const due = [];
	for (const [id, t] of timers)
		if (t.due <= now)
			due.push([id, t]);
	due.sort((a, b) => a[1].due - b[1].due || a[0] - b[0]);
	const sliceEnd = now + 40;
	for (let i = 0; i < due.length; i++) {
		const [id, t] = due[i];
		if (timers.get(id) !== t)
			continue;	/* cleared by an earlier one */
		if (t.every >= 0)
			t.due = now + t.every;
		else
			timers.delete(id);
		try {
			if (typeof t.fn === 'function')
				t.fn.apply(g, t.args);
			else
				api.csp(3, null, null) &&
					(0, evalNative)(String(t.fn));
		} catch (e) {
			report(e);
		}
		if (i + 1 < due.length) {
			api.drain();
			if (api.now() >= sliceEnd)
				break;
		}
	}
	animationCheck();
};

/* ms until the next timer, -1 for none: asked after the microtasks,
 * which may set some (a fetch() answered sets the one of the next) */
api.nextTimer = function () {
	let next = -1;
	const later = api.now();
	for (const t of timers.values()) {
		const d = Math.max(0, t.due - later);
		if (next < 0 || d < next)
			next = d;
	}
	if (pageHidden && next >= 0)
		next = Math.max(next, 1000 - (later - hiddenTick));
	return next;
};

/* Nodes */

function check(n) {
	if (!(n instanceof Node))
		throw new TypeError('not a Node');
	return n;
}

function toNodes(args) {
	if (args.length === 1 && args[0] instanceof Node)
		return args[0];
	const f = api.createFragment();
	for (const a of args)
		api.insert(f, a instanceof Node ? a : api.createText(str(a)), null);
	return f;
}

function insert(parent, node, ref) {
	check(node);
	if (ref !== null && ref !== undefined && (!(ref instanceof Node) ||
	    api.parent(ref) !== parent))
		throw new DOMException('reference is not a child', 'NotFoundError');
	const nodes = api.type(node) === S_FRAG ? api.children(node, true) :
		[node];
	/* a move: out of the page, then in again */
	const moved = customs.size && api.type(node) === S_EL &&
		node.isConnected;
	if (!api.insert(parent, node, ref || null))
		throw new DOMException('cannot insert there',
			'HierarchyRequestError');
	if (moved)
		disconnected(node);
	if (customs.size)
		connected(nodes);
	const rootDoc = rootOf(parent);
	for (const n of nodes) {
		linkLoad(n, false);
		if (api.type(n) === S_EL && typeof HTMLMediaElement === 'function') {
			const mels = n instanceof HTMLMediaElement ? [n] :
				(api.first(n) ? query(n, 'video, audio', 0) : []);
			for (const mel of mels) {
				const st = api.playerState(mel);
				if (mel.isConnected && (mel._wantPlay || (mel.hasAttribute('autoplay') && !mel._userPaused)) &&
				    (!st || st.paused)) {
					addTimer(() => {
						const st2 = api.playerState(mel);
						if (mel.isConnected && (mel._wantPlay || (mel.hasAttribute('autoplay') && !mel._userPaused)) &&
						    (!st2 || st2.paused))
							mel.play().catch(() => {});
					}, 10, [], false);
				}
			}
		}
		if (api.type(n) === S_EL && api.name(n) === 'iframe') {
			if (api.names)
				api.names();
			if (n.isConnected && isBlankIframe(n)) {
				const ifr = n;
				addTimer(() => {
					if (ifr.isConnected && isBlankIframe(ifr))
						dispatch(ifr, new Event('load'));
				}, 0, [], false);
			}
		}
		if (rootDoc && rootDoc._view && api.type(n) === S_EL) {
			if (api.name(n) === 'script')
				runBlankScript(rootDoc, n);
			else
				for (const sc of query(n, 'script', 0))
					runBlankScript(rootDoc, sc);
		}
	}
	return node;
}

/*
 * The load event of <link>. A style sheet's comes when the engine has
 * it (soie_link_sheet(), set by the style pass that fetched it, the
 * first look runs one), error when it failed, looked at every 50 ms
 * and said loaded after 30 s whatever happens; preloads are said
 * loaded from a task (the engine does not fetch them). Links of the
 * parsed page are looked at from the window's load. Loaders wait for it: YouTube's player inserts
 * the link of its CSS and waits for it before it takes a video, and
 * measures itself with that CSS.
 */
const linksLoaded = new WeakSet();
const linksWaiting = new Map();
let linksTimer = 0;
function linkLoad(el, now) {
	if (api.type(el) !== S_EL || api.name(el) !== 'link' ||
	    linksLoaded.has(el) || !el.isConnected || !el.getAttribute('href'))
		return;
	const rel = el.getAttribute('rel') || '';
	if (/(^|\s)stylesheet(\s|$)/i.test(rel)) {
		linksLoaded.add(el);
		linksWaiting.set(el, -(api.now() + 30000));
		if (now)
			linksCheck();
		if (linksWaiting.size && !linksTimer)
			linksTimer = addTimer(linksCheck, 50, [], true);
	} else if (/(^|\s)(preload|modulepreload)(\s|$)/i.test(rel)) {
		linksLoaded.add(el);
		if (now)
			dispatch(el, new Event('load'));
		else
			addTimer(() => dispatch(el, new Event('load')), 0, [],
				false);
	}
}
function linksCheck() {
	const t = api.now();
	for (const [el, until] of linksWaiting) {
		/* a negative deadline: not looked at yet */
		const r = api.linkSheet(el, until < 0);
		if (!r && t < Math.abs(until)) {
			linksWaiting.set(el, Math.abs(until));
			continue;
		}
		linksWaiting.delete(el);
		dispatch(el, new Event(r < 0 ? 'error' : 'load'));
	}
	if (!linksWaiting.size && linksTimer) {
		timers.delete(linksTimer);
		linksTimer = 0;
	}
}

/* Custom elements just inserted in the page: constructed if they were
 * not yet, connectedCallback */
function connected(nodes) {
	for (const n of nodes) {
		if (api.type(n) !== S_EL || !n.isConnected)
			continue;
		for (const el of [n, ...customsIn(n)]) {
			const c = customs.get(api.name(el));
			if (!c)
				continue;
			if (!built.has(el))
				upgrade(el, c);
			else
				callback(el, 'connectedCallback');
		}
	}
}

function textOf(n) {
	const t = api.type(n);
	if (t === S_TEXT || t === S_COMMENT)
		return api.data(n);
	if (t === S_EL || t === S_FRAG)
		return api.text(n);
	return null;
}

class Node extends EventTarget {
	constructor() {
		super();
		throw new TypeError('Illegal constructor');
	}
	get nodeType() { return NODE_TYPE[api.type(this)]; }
	get nodeName() {
		switch (api.type(this)) {
		case S_EL: return this.tagName;
		case S_TEXT: return '#text';
		case S_COMMENT: return '#comment';
		case S_DOC: return '#document';
		case S_FRAG: return '#document-fragment';
		default: return api.name(this);
		}
	}
	get nodeValue() {
		const t = api.type(this);
		return t === S_TEXT || t === S_COMMENT ? api.data(this) : null;
	}
	set nodeValue(v) {
		const t = api.type(this);
		if (t === S_TEXT || t === S_COMMENT)
			api.setData(this, v === null ? '' : str(v));
	}
	get textContent() { return textOf(this); }
	set textContent(v) {
		const t = api.type(this);
		if (t === S_TEXT || t === S_COMMENT) {
			api.setData(this, v === null ? '' : str(v));
			return;
		}
		if (t !== S_EL && t !== S_FRAG)
			return;
		for (let k; (k = api.first(this)); )
			api.remove(k);
		v = v === null || v === undefined ? '' : String(v);
		if (v !== '')
			api.insert(this, api.createText(v), null);
	}
	get ownerDocument() {
		return api.type(this) === S_DOC ? null : api.ownerDoc(this);
	}
	get parentNode() { return api.parent(this); }
	get parentElement() {
		const p = api.parent(this);
		return p && api.type(p) === S_EL ? p : null;
	}
	get childNodes() { return list(api.children(this, false)); }
	get firstChild() { return api.first(this); }
	get lastChild() { return api.last(this); }
	get nextSibling() { return api.next(this); }
	get previousSibling() { return api.prev(this); }
	get isConnected() { return api.connected(this); }
	get baseURI() { return document.baseURI; }
	hasChildNodes() { return !!api.first(this); }
	getRootNode(o) {
		let n = this;
		for (;;) {
			for (let p; (p = api.parent(n)); )
				n = p;
			/* composed: from a shadow root on to its host's */
			const h = o && o.composed && api.host(n);
			if (!h)
				return n;
			n = h;
		}
	}
	appendChild(n) { return insert(this, n, null); }
	insertBefore(n, ref) { return insert(this, n, ref); }
	removeChild(n) {
		check(n);
		if (api.parent(n) !== this)
			throw new DOMException('not a child', 'NotFoundError');
		api.remove(n);
		return n;
	}
	replaceChild(n, old) {
		check(old);
		if (api.parent(old) !== this)
			throw new DOMException('not a child', 'NotFoundError');
		if (n === old)
			return old;
		const ref = api.next(old) === n ? api.next(n) : api.next(old);
		api.remove(old);
		insert(this, n, ref);
		return old;
	}
	cloneNode(deep) {
		const c = api.clone(this, !!deep);
		return c;
	}
	contains(n) {
		for (; n; n = api.parent(n))
			if (n === this)
				return true;
		return false;
	}
	isSameNode(n) { return n === this; }
	isEqualNode(n) {
		if (!(n instanceof Node) || n.nodeType !== this.nodeType)
			return false;
		const a = api.type(this);
		if (a === S_EL)
			return api.serialize(this, true) === api.serialize(n, true);
		if (a === S_TEXT || a === S_COMMENT)
			return api.data(this) === api.data(n);
		return api.serialize(this, false) === api.serialize(n, false);
	}
	compareDocumentPosition(other) {
		if (other === this)
			return 0;
		const chain = (n) => {
			const c = [];
			for (; n; n = api.parent(n))
				c.unshift(n);
			return c;
		};
		const a = chain(this), b = chain(other);
		if (a[0] !== b[0])
			return 1 | 32 | 2;
		let i = 0;
		while (i < a.length && i < b.length && a[i] === b[i])
			i++;
		if (i === a.length)
			return 16 | 4;	/* other is inside this */
		if (i === b.length)
			return 8 | 2;	/* this is inside other */
		for (let k = api.next(a[i]); k; k = api.next(k))
			if (k === b[i])
				return 4;
		return 2;
	}
	normalize() {
		for (let k = api.first(this); k; ) {
			const next = api.next(k);
			if (api.type(k) === S_TEXT) {
				if (api.data(k) === '') {
					api.remove(k);
				} else if (next && api.type(next) === S_TEXT) {
					api.setData(k, api.data(k) + api.data(next));
					api.remove(next);
					continue;
				}
			} else if (api.type(k) === S_EL) {
				k.normalize();
			}
			k = next;
		}
	}
	lookupNamespaceURI() { return null; }
	isDefaultNamespace(ns) { return ns === NS_URI[NS_HTML]; }
}
for (const [k, v] of Object.entries({ ELEMENT_NODE: 1, ATTRIBUTE_NODE: 2,
	TEXT_NODE: 3, CDATA_SECTION_NODE: 4, PROCESSING_INSTRUCTION_NODE: 7,
	COMMENT_NODE: 8, DOCUMENT_NODE: 9, DOCUMENT_TYPE_NODE: 10,
	DOCUMENT_FRAGMENT_NODE: 11, DOCUMENT_POSITION_DISCONNECTED: 1,
	DOCUMENT_POSITION_PRECEDING: 2, DOCUMENT_POSITION_FOLLOWING: 4,
	DOCUMENT_POSITION_CONTAINS: 8, DOCUMENT_POSITION_CONTAINED_BY: 16 })) {
	Node[k] = v;
	Node.prototype[k] = v;
}

/* ChildNode and ParentNode mixins */
const childNode = {
	remove() {
		if (api.parent(this))
			api.remove(this);
	},
	before(...a) {
		const p = api.parent(this);
		if (p)
			insert(p, toNodes(a), this);
	},
	after(...a) {
		const p = api.parent(this);
		if (p)
			insert(p, toNodes(a), api.next(this));
	},
	replaceWith(...a) {
		const p = api.parent(this);
		if (!p)
			return;
		const ref = api.next(this);
		const n = toNodes(a);
		api.remove(this);
		insert(p, n, ref && api.parent(ref) === p ? ref : null);
	},
	get nextElementSibling() {
		let k = api.next(this);
		while (k && api.type(k) !== S_EL)
			k = api.next(k);
		return k;
	},
	get previousElementSibling() {
		let k = api.prev(this);
		while (k && api.type(k) !== S_EL)
			k = api.prev(k);
		return k;
	},
};

function escapeIdent(s) {
	return String(s).replace(/[^a-zA-Z0-9_\u00a0-\uffff-]/g,
		(c) => '\\' + c.charCodeAt(0).toString(16) + ' ')
		.replace(/^(-?)([0-9])/, (m, a, b) => a + '\\3' + b + ' ')
		.replace(/^-$/, '\\-');
}

function query(root, sel, max) {
	try {
		return api.query(root, String(sel), max);
	} catch (e) {
		throw new DOMException("'" + sel + "' is not a valid selector",
			'SyntaxError');
	}
}

const parentNode = {
	get children() {
		const a = list(api.children(this, true));
		a.namedItem = (name) => a.find((e) => e.id === name ||
			e.getAttribute('name') === name) || null;
		return a;
	},
	get firstElementChild() {
		let k = api.first(this);
		while (k && api.type(k) !== S_EL)
			k = api.next(k);
		return k;
	},
	get lastElementChild() {
		let k = api.last(this);
		while (k && api.type(k) !== S_EL)
			k = api.prev(k);
		return k;
	},
	get childElementCount() { return api.children(this, true).length; },
	append(...a) { insert(this, toNodes(a), null); },
	prepend(...a) { insert(this, toNodes(a), api.first(this)); },
	replaceChildren(...a) {
		const n = toNodes(a);
		for (let k; (k = api.first(this)); )
			api.remove(k);
		insert(this, n, null);
	},
	querySelector(sel) { return query(this, sel, 1)[0] || null; },
	querySelectorAll(sel) { return list(query(this, sel, 0)); },
	getElementsByTagName(name) {return liveList(() => {
		name = String(name);
		return (query(this, name === '*' ? '*' :
			escapeIdent(name), 0));
	}); },
	getElementsByTagNameNS(ns, name) {return liveList(() => {
		const all = query(this, '*', 0);
		name = String(name);
		return (name === '*' ? all :
			all.filter((e) => e.localName === name));
	}); },
	getElementsByClassName(names) {return liveList(() => {
		const c = String(names).trim().split(/\s+/).filter(Boolean);
		if (!c.length)
			return ([]);
		return (query(this, c.map((x) => '.' + escapeIdent(x))
			.join(''), 0));
	}); },
};

function mixin(cls, m) {
	for (const k of Object.getOwnPropertyNames(m))
		Object.defineProperty(cls.prototype, k,
			Object.getOwnPropertyDescriptor(m, k));
}

class CharacterData extends Node {
	get data() { return api.data(this); }
	set data(v) { api.setData(this, v === null ? '' : str(v)); }
	get length() { return api.data(this).length; }
	appendData(s) { this.data += s; }
	insertData(o, s) {
		const d = this.data;
		this.data = d.slice(0, o) + s + d.slice(o);
	}
	deleteData(o, n) {
		const d = this.data;
		this.data = d.slice(0, o) + d.slice(o + n);
	}
	replaceData(o, n, s) {
		const d = this.data;
		this.data = d.slice(0, o) + s + d.slice(o + n);
	}
	substringData(o, n) { return this.data.substr(o, n); }
}
mixin(CharacterData, childNode);

class Text extends CharacterData {
	constructor(data = '') {
		return api.createText(str(data));
	}
	get wholeText() { return this.data; }
	get assignedSlot() { return assignedSlot(this); }
	splitText(o) {
		const d = this.data;
		const t = api.createText(d.slice(o));
		this.data = d.slice(0, o);
		const p = api.parent(this);
		if (p)
			api.insert(p, t, api.next(this));
		return t;
	}
}
class CDATASection extends Text {}
/* never made by the HTML parser: there for scripts that patch it */
class ProcessingInstruction extends CharacterData {
	get target() { return ''; }
}
class Comment extends CharacterData {
	constructor(data = '') {
		return api.createComment(str(data));
	}
}
class DocumentType extends Node {
	get name() { return api.name(this); }
	get publicId() { return ''; }
	get systemId() { return ''; }
}
mixin(DocumentType, { remove: childNode.remove });

class DocumentFragment extends Node {
	constructor() {
		return api.createFragment();
	}
	getElementById(id) {
		return api.byId(this, String(id));
	}
}
mixin(DocumentFragment, parentNode);

/*
 * Closed shadow roots: no property a page can read or set (on a node,
 * an event, a sheet, a root) leads into one or changes what it does.
 * What dom.js keeps about roots, sheets and events is in these maps
 * and in private fields, never in `_x` properties.
 */
/* attachShadow()'s options of a root: delegatesFocus... */
const rootInit = new WeakMap();
/* adoptedStyleSheets of a root: { list, view }, the list the engine
 * reads and the one object scripts get and change (ObservableArray) */
const rootSheets = new WeakMap();
/* the roots that adopted a sheet, to be told when it changes: a Set of
 * WeakRefs (a sheet shared by every instance must not hold them), one
 * WeakRef per root (rootRef): adopting again adds nothing */
const sheetRoots = new WeakMap(), rootRef = new WeakMap();
/* the elements that called attachInternals() */
const hasInternals = new WeakSet();
/* the constructors of ElementInternals and CustomStateSet take it:
 * pages cannot make one */
const PRIVATE = {};

/* An ObservableArray of style sheets over a: changed() after a change */
function sheetView(a, changed) {
	return new Proxy(a, {
		set: (o, k, x) => {
			if (typeof k === 'string' && /^\d+$/.test(k) &&
			    !(x instanceof CSSStyleSheet))
				throw new TypeError('not a CSSStyleSheet');
			o[k] = x;
			changed(o.slice());
			return true;
		},
	});
}
function sheetsOf(root) {
	let o = rootSheets.get(root);
	if (!o) {
		const list = [];
		o = { list, view: sheetView(list, (v) => adoptRoot(root, v)) };
		rootSheets.set(root, o);
	}
	return o;
}
/* root's adopted sheets are now v, in place (scripts keep the view) */
function adoptRoot(root, v) {
	if (v.some((s) => !(s instanceof CSSStyleSheet)))
		throw new TypeError('not a CSSStyleSheet');
	const list = sheetsOf(root).list;
	let ref = rootRef.get(root);
	if (!ref)
		rootRef.set(root, ref = new WeakRef(root));
	list.length = 0;
	list.push(...v);
	for (const s of v) {
		let set = sheetRoots.get(s);
		if (!set)
			sheetRoots.set(s, set = new Set());
		set.add(ref);
	}
	syncRoot(root);
}
function initOf(root) { return rootInit.get(root) || {}; }
/* the engine's text of root's adopted sheets, in their order */
function syncRoot(root) {
	api.shadowCss(root, sheetsOf(root).list.map((s) => s._read())
		.join('\n'));
}

/* A shadow root: the engine's (soie_attach_shadow()), rendered in
 * place of its host's children, which its slots show. Its wrapper
 * lives as long as its host's tree, what scripts put on it too. */
class ShadowRoot extends DocumentFragment {
	constructor() {
		throw new TypeError('Illegal constructor');
	}
	get host() { return api.host(this); }
	get mode() { return api.shadowOpen(this) ? 'open' : 'closed'; }
	get delegatesFocus() { return !!initOf(this).delegatesFocus; }
	get slotAssignment() { return 'named'; }
	get clonable() { return !!initOf(this).clonable; }
	get serializable() { return !!initOf(this).serializable; }
	get innerHTML() { return api.serialize(this, false); }
	/* parsed as the host's children would be; scripts in it never
	 * run (api.parse) */
	set innerHTML(v) {
		for (let k; (k = api.first(this)); )
			api.remove(k);
		v = v === null ? '' : String(v);
		if (v !== '')
			insert(this, api.parse(api.host(this), v), null);
	}
	/* without its own shadow roots: options asking for them are not
	 * done, nor declarative ones in setHTMLUnsafe() */
	getHTML() { return this.innerHTML; }
	setHTMLUnsafe(v) { this.innerHTML = v; }
	/* the focused element, or the host of the shadow tree in this
	 * one that holds it */
	get activeElement() {
		const a = activeElement && retarget(activeElement, this);
		return a && rootOf(a) === this ? a : null;
	}
	get styleSheets() {
		return list(list(query(this, 'style', 0)).map(styleSheet));
	}
	/* push() and the like change it too, as an ObservableArray */
	get adoptedStyleSheets() { return sheetsOf(this).view; }
	set adoptedStyleSheets(v) { adoptRoot(this, Array.from(v)); }
}

/* Elements that may be shadow hosts, besides custom elements */
const SHADOW_HOSTS = new Set(['article', 'aside', 'blockquote', 'body',
	'div', 'footer', 'h1', 'h2', 'h3', 'h4', 'h5', 'h6', 'header', 'main',
	'nav', 'p', 'section', 'span']);

/* Slots, assigned as the engine does (lib/dom.c slot_of()): a host's
 * child goes to the first slot of the shadow tree named as its slot
 * attribute; text to the one without a name */
function slotName(n) {
	const t = api.type(n);
	return t === S_TEXT ? '' : t === S_EL ? api.getAttr(n, 'slot') || '' :
		null;
}
function slotNamed(root, name) {
	return query(root, 'slot', 0).find((s) =>
		(api.getAttr(s, 'name') || '') === name) || null;
}
/* Element and Text assignedSlot: none from a closed tree */
function assignedSlot(n) {
	const h = api.parent(n), r = h && api.shadowRoot(h);
	const name = slotName(n);
	return r && name !== null ? slotNamed(r, name) : null;
}
function assigned(slot, flatten, elements) {
	const root = slot.getRootNode(), h = api.host(root);
	let a = [];
	if (h) {
		const name = api.getAttr(slot, 'name') || '';
		if (slotNamed(root, name) === slot)
			a = api.children(h, false).filter((n) =>
				slotName(n) === name);
	}
	if (flatten && h) {
		/* nothing assigned: its own children; slots in it: theirs */
		if (!a.length)
			a = api.children(slot, false).filter((n) =>
				slotName(n) !== null);
		a = a.flatMap((n) => api.type(n) === S_EL &&
			api.name(n) === 'slot' && api.host(n.getRootNode()) ?
			assigned(n, true, false) : [n]);
	}
	return elements ? a.filter((n) => api.type(n) === S_EL) : a;
}

/* ElementInternals.states: a Set that tells the engine, for :state() */
class CustomStateSet extends Set {
	#el;
	constructor(key, el) {
		if (key !== PRIVATE)
			throw new TypeError('Illegal constructor');
		super();
		this.#el = el;
	}
	#sync() { api.states(this.#el, [...this].join(' ')); }
	add(v) {
		super.add(String(v));
		this.#sync();
		return this;
	}
	delete(v) {
		const r = super.delete(String(v));
		this.#sync();
		return r;
	}
	clear() {
		super.clear();
		this.#sync();
	}
	has(v) { return super.has(String(v)); }
}

/* Only attachInternals() makes one: whoever holds it gets the element's
 * closed shadow root, the element is private (a page that set it would
 * read any root) */
class ElementInternals {
	#el;
	#value = null;
	constructor(key, el) {
		if (key !== PRIVATE)
			throw new TypeError('Illegal constructor');
		this.#el = el;
		this.states = new CustomStateSet(PRIVATE, el);
		this.validationMessage = '';
		this.validity = { valid: true };
		this.role = null;
	}
	get shadowRoot() { return api.shadow(this.#el) || null; }
	get form() { return this.#el.closest('form'); }
	get labels() { return list([]); }
	get willValidate() { return true; }
	setFormValue(v) { this.#value = v; }
	setValidity(flags, message) {
		this.validity = Object.assign({ valid: true }, flags);
		for (const k in flags)
			if (flags[k])
				this.validity.valid = false;
		this.validationMessage = this.validity.valid ? '' :
			String(message || '');
	}
	checkValidity() { return this.validity.valid; }
	reportValidity() { return this.validity.valid; }
}

/* Attributes */

class Attr {
	constructor(el, name, value, ns) {
		this.ownerElement = el;
		this.name = name;
		this.localName = name.replace(/^[^:]*:/, '');
		this.namespaceURI = NS_URI[ns] || null;
		this.prefix = name.includes(':') ? name.split(':')[0] : null;
		this._value = value;
	}
	get value() { return this._value; }
	set value(v) {
		this._value = String(v);
		if (this.ownerElement)
			this.ownerElement.setAttribute(this.name, this._value);
	}
	get nodeValue() { return this._value; }
	get nodeName() { return this.name; }
	get specified() { return true; }
}

class DOMStringMap {
	constructor() {
		throw new TypeError('Illegal constructor');
	}
}

class DOMTokenList {
	constructor(el, attr) {
		this._el = el;
		this._attr = attr;
	}
	_get() {
		const v = this._el.getAttribute(this._attr);
		return v ? v.trim().split(/[ \t\n\f\r]+/).filter(Boolean) : [];
	}
	_set(a) { this._el.setAttribute(this._attr, a.join(' ')); }
	get length() { return [...new Set(this._get())].length; }
	get value() { return this._el.getAttribute(this._attr) || ''; }
	set value(v) { this._el.setAttribute(this._attr, String(v)); }
	item(i) {
		const a = [...new Set(this._get())];
		return i < a.length ? a[i] : null;
	}
	contains(t) { return this._get().includes(String(t)); }
	add(...t) {
		const a = this._get();
		for (const x of t) {
			if (x === '' || /\s/.test(x))
				throw new DOMException('bad token', x === '' ?
					'SyntaxError' : 'InvalidCharacterError');
			if (!a.includes(String(x)))
				a.push(String(x));
		}
		this._set([...new Set(a)]);
	}
	remove(...t) {
		const r = t.map(String);
		this._set([...new Set(this._get().filter((x) => !r.includes(x)))]);
	}
	toggle(t, force) {
		t = String(t);
		const has = this.contains(t);
		if (force === undefined ? has : !force) {
			if (has)
				this.remove(t);
			return false;
		}
		if (!has)
			this.add(t);
		return true;
	}
	replace(a, b) {
		const l = this._get();
		const i = l.indexOf(String(a));
		if (i < 0)
			return false;
		l[i] = String(b);
		this._set([...new Set(l)]);
		return true;
	}
	supports() { return true; }
	forEach(fn, self) { [...new Set(this._get())].forEach(fn, self); }
	entries() { return [...new Set(this._get())].entries(); }
	keys() { return [...new Set(this._get())].keys(); }
	values() { return [...new Set(this._get())].values(); }
	[Symbol.iterator]() { return this.values(); }
	toString() { return this.value; }
}

/* Inline style: the style attribute as a declaration list */

function camelToKebab(p) {
	if (p === 'cssFloat')
		return 'float';
	if (p.startsWith('--'))
		return p;
	return p.replace(/^(webkit|moz|ms|o)(?=[A-Z])/, '-$1')
		.replace(/[A-Z]/g, (c) => '-' + c.toLowerCase());
}

function parseDecls(s) {
	const out = [];
	let i = 0, depth = 0, quote = null, startDecl = 0;
	s = s || '';
	const push = (d) => {
		const c = d.indexOf(':');
		if (c < 0)
			return;
		const name = d.slice(0, c).trim();
		let value = d.slice(c + 1).trim(), prio = '';
		const m = /\s*!\s*important\s*$/i.exec(value);
		if (m) {
			value = value.slice(0, m.index);
			prio = 'important';
		}
		if (name)
			out.push([name.startsWith('--') ? name :
				name.toLowerCase(), value, prio]);
	};
	for (; i < s.length; i++) {
		const c = s[i];
		if (quote) {
			if (c === '\\')
				i++;
			else if (c === quote)
				quote = null;
		} else if (c === '"' || c === "'") {
			quote = c;
		} else if (c === '(') {
			depth++;
		} else if (c === ')') {
			depth--;
		} else if (c === ';' && depth <= 0) {
			push(s.slice(startDecl, i));
			startDecl = i + 1;
		}
	}
	push(s.slice(startDecl));
	return out;
}

/* Serialized as browsers give them back (CSSOM): a hex color becomes
 * rgb() or rgba() ("#252b3b": "rgb(37, 43, 59)"; Startpage compares
 * that string before showing its dark pages); url() and strings are
 * left alone */
const HEX_OR_SKIP = /url\([^)]*\)|"(?:\\.|[^"\\])*"|'(?:\\.|[^'\\])*'|#([0-9a-fA-F]+)\b/g;
function serializeValue(v) {
	return v.indexOf('#') < 0 ? v : v.replace(HEX_OR_SKIP, (m, h) => {
		if (!h || ![3, 4, 6, 8].includes(h.length))
			return m;
		if (h.length < 6)
			h = h.replace(/./g, '$&$&');
		const n = [0, 2, 4, 6].map((i) => parseInt(h.slice(i, i + 2), 16));
		if (h.length === 6 || n[3] === 255)
			return 'rgb(' + n.slice(0, 3).join(', ') + ')';
		/* the shortest alpha that gives the same byte back */
		let a = Math.round(n[3] / 255 * 100) / 100;
		if (Math.round(a * 255) !== n[3])
			a = Math.round(n[3] / 255 * 1000) / 1000;
		return 'rgba(' + n.slice(0, 3).join(', ') + ', ' + a + ')';
	});
}

class CSSStyleDeclaration {
	constructor(el) { this._el = el; }
	_get() { return parseDecls(this._el.getAttribute('style')); }
	_set(d) {
		const s = d.map(([n, v, p]) => n + ': ' + v +
			(p ? ' !important' : '') + ';').join(' ');
		if (s || this._el.hasAttribute('style'))
			this._el.setAttribute('style', s);
	}
	get cssText() {
		return this._get().map(([n, v, p]) => n + ': ' +
			(n.startsWith('--') ? v : serializeValue(v)) +
			(p ? ' !important' : '') + ';').join(' ');
	}
	set cssText(v) { this._el.setAttribute('style', str(v)); }
	get length() { return this._get().length; }
	item(i) {
		const d = this._get();
		return i < d.length ? d[i][0] : '';
	}
	getPropertyValue(name) {
		name = String(name);
		if (!name.startsWith('--'))
			name = name.toLowerCase();
		const d = this._get().filter((x) => x[0] === name);
		if (!d.length)
			return '';
		return name.startsWith('--') ? d[d.length - 1][1] :
			serializeValue(d[d.length - 1][1]);
	}
	getPropertyPriority(name) {
		const d = this._get().filter((x) => x[0] === name);
		return d.length ? d[d.length - 1][2] : '';
	}
	setProperty(name, value, prio) {
		name = String(name);
		if (!name.startsWith('--'))
			name = name.toLowerCase();
		value = value === null || value === undefined ? '' :
			String(value).trim();
		const d = this._get().filter((x) => x[0] !== name);
		if (value !== '')
			d.push([name, value, prio === 'important' ?
				'important' : '']);
		this._set(d);
	}
	removeProperty(name) {
		const v = this.getPropertyValue(name);
		this._set(this._get().filter((x) => x[0] !== name));
		return v;
	}
}

const styleHandler = {
	get(t, p, r) {
		if (typeof p !== 'string' || p in t)
			return Reflect.get(t, p, r);
		if (/^\d+$/.test(p))
			return t.item(+p);
		return t.getPropertyValue(camelToKebab(p));
	},
	set(t, p, v, r) {
		if (typeof p !== 'string' || p in t || p.startsWith('_'))
			return Reflect.set(t, p, v, r);
		t.setProperty(camelToKebab(p), v);
		return true;
	},
	has(t, p) { return true; },
};

/* Computed style: values from the cascade, read on demand */
function computedStyle(el, pseudo) {
	/* a CSSStyleDeclaration, as pages check (instanceof, its tag) */
	const t = Object.setPrototypeOf({
		getPropertyValue: (p) => api.style(el, String(p), pseudo || null),
		getPropertyPriority: () => '',
		setProperty() {
			throw new DOMException('computed style',
				'NoModificationAllowedError');
		},
		removeProperty() {
			throw new DOMException('computed style',
				'NoModificationAllowedError');
		},
		item: () => '',
		length: 0,
	}, CSSStyleDeclaration.prototype);
	return new Proxy(t, {
		get(o, p) {
			/* before the prototype's, which read an inline style */
			if (p === 'cssText')
				return '';
			if (typeof p !== 'string' || p in o)
				return o[p];
			return api.style(el, camelToKebab(p), pseudo || null);
		},
		set() { return true; },
	});
}

/* Elements */

function lowerHTML(el, name) {
	name = String(name);
	return api.ns(el) === NS_HTML ? name.toLowerCase() : name;
}

function reflect(cls, attrs, kind) {
	for (const a of attrs) {
		const [prop, attr] = Array.isArray(a) ? a : [a, a.toLowerCase()];
		if (Object.prototype.hasOwnProperty.call(cls.prototype, prop))
			continue;
		const d = kind === 'bool' ? {
			get() { return api.getAttr(this, attr) !== null; },
			set(v) {
				if (v)
					api.setAttr(this, attr, '');
				else
					api.removeAttr(this, attr);
			},
		} : kind === 'url' ? {
			get() {
				const v = api.getAttr(this, attr);
				return v === null ? '' :
					api.resolve(document.baseURI, v) || v;
			},
			set(v) { api.setAttr(this, attr, str(v)); },
		} : kind === 'int' ? {
			get() {
				const v = parseInt(api.getAttr(this, attr), 10);
				return isNaN(v) ? 0 : v;
			},
			set(v) { api.setAttr(this, attr, String(v | 0)); },
		} : {
			get() {
				const v = api.getAttr(this, attr);
				return v === null ? '' : v;
			},
			set(v) { api.setAttr(this, attr, str(v)); },
		};
		d.configurable = true;
		Object.defineProperty(cls.prototype, prop, d);
	}
}

class Element extends Node {
	/* an XML element of a vocabulary the DOM has no namespace for
	 * keeps its prefix in its name */
	get localName() {
		const n = api.name(this);
		return api.ns(this) ? n : n.replace(/^[^:]+:(?=.)/, '');
	}
	get tagName() {
		const n = api.name(this);
		return api.ns(this) === NS_HTML ? n.toUpperCase() : n;
	}
	get namespaceURI() { return NS_URI[api.ns(this)]; }
	get prefix() {
		const m = !api.ns(this) && /^([^:]+):./.exec(api.name(this));
		return m ? m[1] : null;
	}
	get id() { return api.getAttr(this, 'id') || ''; }
	set id(v) { api.setAttr(this, 'id', str(v)); }
	get className() { return api.getAttr(this, 'class') || ''; }
	set className(v) { api.setAttr(this, 'class', str(v)); }
	get classList() {
		return this._classList ||
			(this._classList = new DOMTokenList(this, 'class'));
	}
	set classList(v) { this.className = v; }
	/* CSS Shadow Parts: what ::part() of its host names it */
	get part() {
		return this._part ||
			(this._part = new DOMTokenList(this, 'part'));
	}
	set part(v) { this.setAttribute('part', String(v)); }
	get attributes() {
		const a = api.attrs(this).map(([n, v, ns]) =>
			new Attr(this, n, v, ns));
		a.getNamedItem = (n) => a.find((x) => x.name === n) || null;
		a.item = (i) => a[i] || null;
		a.removeNamedItem = (n) => {
			const x = a.getNamedItem(n);

			if (!x)
				throw new DOMException('no such attribute',
					'NotFoundError');
			return this.removeAttributeNode(x);
		};
		a.setNamedItem = (x) => this.setAttributeNode(x);
		for (const x of a) {
			x._map = a;
			if (!(x.name in a))
				a[x.name] = x;
		}
		return a;
	}
	hasAttributes() { return api.attrs(this).length > 0; }
	getAttributeNames() { return api.attrs(this).map((x) => x[0]); }
	getAttribute(n) { return api.getAttr(this, lowerHTML(this, n)); }
	getAttributeNS(ns, n) { return api.getAttr(this, String(n)); }
	setAttribute(n, v) {
		n = lowerHTML(this, n);
		if (!/^[^\s"'>\/=\0]+$/.test(n))
			throw new DOMException('bad attribute name',
				'InvalidCharacterError');
		api.setAttr(this, n, str(v));
		if (n === 'src' && this._loadOnSrc)
			this._loadOnSrc();
		if ((n === 'href' || n === 'rel') && api.name(this) === 'link')
			linkLoad(this, false);
		if (n === 'src' && typeof HTMLMediaElement === 'function' && this instanceof HTMLMediaElement)
			mediaLoad(this);
		if (n === 'muted' && typeof HTMLMediaElement === 'function' && this instanceof HTMLMediaElement)
			api.player(this, M_MUTE, 1);
		if ((n === 'width' || n === 'height') && this._resized)
			this._resized();
	}
	setAttributeNS(ns, n, v) {
		this.setAttribute(String(n).replace(/^xlink:|^xml:/, ''), v);
	}
	removeAttribute(n) {
		n = lowerHTML(this, n);
		api.removeAttr(this, n);
		if (n === 'muted' && typeof HTMLMediaElement === 'function' && this instanceof HTMLMediaElement)
			api.player(this, M_MUTE, 0);
	}
	removeAttributeNS(ns, n) { api.removeAttr(this, String(n)); }
	hasAttribute(n) { return api.getAttr(this, lowerHTML(this, n)) !== null; }
	hasAttributeNS(ns, n) { return api.getAttr(this, String(n)) !== null; }
	toggleAttribute(n, force) {
		const has = this.hasAttribute(n);
		if (force === undefined ? has : !force) {
			this.removeAttribute(n);
			return false;
		}
		if (!has)
			this.setAttribute(n, '');
		return true;
	}
	getAttributeNode(n) {
		const v = this.getAttribute(n);
		return v === null ? null : new Attr(this, lowerHTML(this, n), v, 0);
	}
	setAttributeNode(a) {
		const old = this.getAttributeNode(a.name);

		this.setAttribute(a.name, a.value);
		a.ownerElement = this;
		return old;
	}
	/* The map the node came from loses it too: the map is a copy
	 * here, and React empties an element with
	 * "while (attrs.length) el.removeAttributeNode(attrs[0])", which
	 * never ends on a copy that stays full */
	removeAttributeNode(a) {
		const m = a && a._map;

		if (!a || this.getAttribute(a.name) === null)
			throw new DOMException('no such attribute',
				'NotFoundError');
		api.removeAttr(this, a.name);
		if (m && m.indexOf(a) >= 0) {
			m.splice(m.indexOf(a), 1);
			if (m[a.name] === a)
				delete m[a.name];
		}
		a.ownerElement = null;
		a._map = null;
		return a;
	}
	get innerHTML() {
		return api.serialize(this, false);
	}
	set innerHTML(v) {
		const target = api.content(this) || this;
		for (let k; (k = api.first(target)); )
			api.remove(k);
		v = v === null ? '' : String(v);
		if (v !== '')
			insert(target, api.parse(this, v), null);
	}
	get outerHTML() { return api.serialize(this, true); }
	set outerHTML(v) {
		const p = api.parent(this);
		if (!p)
			return;
		if (api.type(p) === S_DOC)
			throw new DOMException('outerHTML of the root',
				'NoModificationAllowedError');
		const f = api.parse(api.type(p) === S_EL ? p : null, str(v));
		insert(p, f, this);
		api.remove(this);
	}
	insertAdjacentHTML(pos, html) {
		pos = String(pos).toLowerCase();
		const p = api.parent(this);
		const ctx = pos === 'beforebegin' || pos === 'afterend' ? p : this;
		const f = api.parse(ctx && api.type(ctx) === S_EL ? ctx : null,
			String(html));
		this._adjacent(pos, f);
	}
	insertAdjacentElement(pos, el) {
		return this._adjacent(String(pos).toLowerCase(), check(el));
	}
	insertAdjacentText(pos, text) {
		this._adjacent(String(pos).toLowerCase(),
			api.createText(String(text)));
	}
	_adjacent(pos, n) {
		const p = api.parent(this);
		switch (pos) {
		case 'beforebegin':
			if (!p)
				return null;
			insert(p, n, this);
			break;
		case 'afterbegin':
			insert(this, n, api.first(this));
			break;
		case 'beforeend':
			insert(this, n, null);
			break;
		case 'afterend':
			if (!p)
				return null;
			insert(p, n, api.next(this));
			break;
		default:
			throw new DOMException('bad position', 'SyntaxError');
		}
		return n;
	}
	matches(sel) {
		try {
			return api.matches(this, String(sel));
		} catch (e) {
			throw new DOMException("'" + sel +
				"' is not a valid selector", 'SyntaxError');
		}
	}
	webkitMatchesSelector(sel) { return this.matches(sel); }
	closest(sel) {
		for (let n = this; n && api.type(n) === S_EL; n = api.parent(n))
			if (n.matches(sel))
				return n;
		return null;
	}
	get style() {
		return this[STYLE] || (this[STYLE] = new Proxy(
			new CSSStyleDeclaration(this), styleHandler));
	}
	set style(v) { this.setAttribute('style', v); }
	get dataset() {
		if (this._dataset)
			return this._dataset;
		const el = this;
		const attr = (p) => 'data-' + p.replace(/[A-Z]/g,
			(c) => '-' + c.toLowerCase());
		const prop = (a) => a.slice(5).replace(/-([a-z])/g,
			(m, c) => c.toUpperCase());
		return (this._dataset = new Proxy(Object.create(DOMStringMap.prototype), {
			get(t, p, r) {
				if (typeof p !== 'string')
					return Reflect.get(t, p, r);
				const v = el.getAttribute(attr(p));
				return v === null ? (p in t ? t[p] : undefined) : v;
			},
			set(t, p, v) {
				el.setAttribute(attr(p), v);
				return true;
			},
			deleteProperty(t, p) {
				el.removeAttribute(attr(p));
				return true;
			},
			has(t, p) { return typeof p === 'string' ? el.hasAttribute(attr(p)) : Reflect.has(t, p); },
			ownKeys() {
				return el.getAttributeNames()
					.filter((a) => a.startsWith('data-')).map(prop);
			},
			getOwnPropertyDescriptor(t, p) {
				if (typeof p !== 'string')
					return Reflect.getOwnPropertyDescriptor(t, p);
				const v = el.getAttribute(attr(p));
				return v === null ? undefined : { value: v,
					enumerable: true, configurable: true,
					writable: true };
			},
		}));
	}
	getBoundingClientRect() {
		const r = api.rect(this) || [0, 0, 0, 0];
		const v = api.viewport();
		let fixed = false;
		for (let n = this; n && n instanceof Element; n = api.up(n)) {
			if (api.style(n, 'position') === 'fixed') {
				fixed = true;
				break;
			}
		}
		return fixed ? new DOMRect(r[0], r[1], r[2], r[3]) :
			new DOMRect(r[0] - v[2], r[1] - v[3], r[2], r[3]);
	}
	getClientRects() {
		const r = api.rect(this);
		return list(r ? [this.getBoundingClientRect()] : []);
	}
	get clientWidth() {
		if (this === document.documentElement)
			return api.viewport()[0];
		const s = api.scrollInfo(this);
		if (s)
			return Math.round(s[4]);
		const r = api.rect(this);
		return r ? Math.round(r[2]) : 0;
	}
	get clientHeight() {
		if (this === document.documentElement)
			return api.viewport()[1];
		const s = api.scrollInfo(this);
		if (s)
			return Math.round(s[5]);
		const r = api.rect(this);
		return r ? Math.round(r[3]) : 0;
	}
	/* its top and left borders */
	get clientTop() {
		if (!api.rect(this))
			return 0;
		return Math.round(parseFloat(api.style(this,
			'border-top-width')) || 0);
	}
	get clientLeft() {
		if (!api.rect(this))
			return 0;
		return Math.round(parseFloat(api.style(this,
			'border-left-width')) || 0);
	}
	/* the page's for the root and the body, else the element's when
	 * its overflow scrolls (api.scrollInfo()) */
	get scrollWidth() {
		if (this === document.documentElement || this === document.body)
			return api.viewport()[0];
		const s = api.scrollInfo(this);
		return s ? Math.round(s[2]) : this.clientWidth;
	}
	get scrollHeight() {
		if (this === document.documentElement || this === document.body)
			return Math.max(api.pageHeight(), api.viewport()[1]);
		const s = api.scrollInfo(this);
		return s ? Math.round(s[3]) : this.clientHeight;
	}
	get scrollTop() {
		if (this === document.documentElement || this === document.body)
			return api.viewport()[3];
		const s = api.scrollInfo(this);
		return s ? s[1] : 0;
	}
	set scrollTop(v) {
		if (this === document.documentElement || this === document.body)
			api.scroll(api.viewport()[2], +v || 0);
		else
			scrollElement(this, null, +v || 0);
	}
	get scrollLeft() {
		if (this === document.documentElement || this === document.body)
			return api.viewport()[2];
		const s = api.scrollInfo(this);
		return s ? s[0] : 0;
	}
	set scrollLeft(v) {
		if (this === document.documentElement || this === document.body)
			api.scroll(+v || 0, api.viewport()[3]);
		else
			scrollElement(this, +v || 0, null);
	}
	scrollIntoView(arg) {
		const end = arg === false || (arg && arg.block === 'end');
		const nearest = arg && arg.block === 'nearest';
		/* the elements that scroll, inner first, then the page */
		for (let a = this.parentElement; a && a !== document.body &&
		     a !== document.documentElement; a = a.parentElement) {
			const s = api.scrollInfo(a);
			const r = api.rect(this), ar = api.rect(a);
			if (!s || !r || !ar)
				continue;
			const top = ar[1] + a.clientTop, bottom = top + s[5];
			let d = end ? r[1] + r[3] - bottom : r[1] - top;
			if (nearest)
				d = r[1] < top ? r[1] - top :
					r[1] + r[3] > bottom ?
					Math.min(r[1] + r[3] - bottom, r[1] - top) : 0;
			if (d)
				scrollElement(a, null, s[1] + d);
		}
		const r = api.rect(this);
		if (!r)
			return;
		const v = api.viewport();
		if (nearest && r[1] >= v[3] && r[1] + r[3] <= v[3] + v[1])
			return;
		api.scroll(v[2], end ? r[1] + r[3] - v[1] : r[1]);
	}
	scroll(x, y) { this.scrollTo(x, y); }
	scrollTo(x, y) {
		if (this === document.documentElement || this === document.body)
			return g.scrollTo(x, y);
		if (x && typeof x === 'object')
			scrollElement(this, x.left === undefined ? null :
				+x.left || 0, x.top === undefined ? null :
				+x.top || 0);
		else
			scrollElement(this, +x || 0, +y || 0);
	}
	scrollBy(x, y) {
		if (this === document.documentElement || this === document.body)
			return g.scrollBy(x, y);
		const s = api.scrollInfo(this);
		if (!s)
			return;
		if (x && typeof x === 'object')
			scrollElement(this, s[0] + (+x.left || 0),
				s[1] + (+x.top || 0));
		else
			scrollElement(this, s[0] + (+x || 0), s[1] + (+y || 0));
	}
	/* What a custom element keeps to itself: its shadow root even
	 * closed, its states (:state()), its value in a form. The
	 * validity is kept and nothing more, a form does not take the
	 * value (Material's components ask for the object when they are
	 * built, and threw without it) */
	attachInternals() {
		if (api.ns(this) !== NS_HTML || !customs.has(api.name(this)))
			throw new DOMException('not a custom element',
				'NotSupportedError');
		if (hasInternals.has(this))
			throw new DOMException('internals attached already',
				'NotSupportedError');
		hasInternals.add(this);
		return new ElementInternals(PRIVATE, this);
	}
	attachShadow(init) {
		const name = api.name(this), open = !init ||
			init.mode !== 'closed';

		if (api.ns(this) !== NS_HTML || !(SHADOW_HOSTS.has(name) ||
		    /^[a-z][^A-Z]*-/.test(name)))
			throw new DOMException(name +
				' cannot have a shadow root',
				'NotSupportedError');
		let r = api.attachShadow(this, open);
		if (!r) {
			/* a declarative root (server-side rendered) of that
			 * mode: emptied, the component's from now on */
			r = api.shadow(this);
			if (!r || api.shadowOpen(r) !== open ||
			    !api.shadowClaim(r))
				throw new DOMException('already a shadow host',
					'NotSupportedError');
			for (let k; (k = api.first(r)); )
				api.remove(k);
		}
		rootInit.set(r, { delegatesFocus: !!(init &&
			init.delegatesFocus), clonable: !!(init &&
			init.clonable), serializable: !!(init &&
			init.serializable) });
		return r;
	}
	get shadowRoot() { return api.shadowRoot(this); }
	get contentEditable() {
		const v = this.getAttribute('contenteditable');
		if (v === null) return 'inherit';
		const l = String(v).toLowerCase();
		if (l === '' || l === 'true') return 'true';
		if (l === 'plaintext-only') return 'plaintext-only';
		if (l === 'false') return 'false';
		return 'inherit';
	}
	set contentEditable(v) {
		const l = String(v).toLowerCase();
		if (l === 'inherit') this.removeAttribute('contenteditable');
		else if (l === 'true' || l === '' || l === 'false' || l === 'plaintext-only')
			this.setAttribute('contenteditable', l === '' ? 'true' : l);
	}
	get isContentEditable() {
		for (let n = this; n && n.nodeType === 1; n = n.parentNode) {
			const v = n.getAttribute('contenteditable');
			if (v !== null) {
				const l = String(v).toLowerCase();
				if (l === 'false') return false;
				if (l === '' || l === 'true' || l === 'plaintext-only') return true;
			}
		}
		return false;
	}
	get assignedSlot() { return assignedSlot(this); }
	animate(kf, opts) {
		const dur = typeof opts === 'number' ? opts : (opts && typeof opts.duration === 'number' ? opts.duration : 0);
		const eff = {
			target: this,
			getTiming() { return { duration: dur, delay: 0, endDelay: 0, iterations: 1, fill: 'none', direction: 'normal', easing: 'linear' }; },
			getComputedTiming() { return { duration: dur, activeDuration: dur, endTime: dur, localTime: dur, progress: 1, currentIteration: 0 }; },
			updateTiming() {},
		};
		const p = Promise.resolve();
		return {
			effect: eff, finished: p, ready: p, playState: 'finished',
			currentTime: dur, startTime: 0, playbackRate: 1,
			onfinish: null, oncancel: null,
			cancel() {}, finish() {}, play() {}, pause() {}, reverse() {},
			addEventListener() {}, removeEventListener() {},
		};
	}
	getAnimations() { return []; }
	requestFullscreen() { return Promise.reject(new DOMException('',
		'NotSupportedError')); }
	setPointerCapture() {}
	releasePointerCapture() {}
	hasPointerCapture() { return false; }
}
mixin(Element, childNode);
mixin(Element, parentNode);
for (const ev of ['click', 'dblclick', 'mousedown', 'mouseup', 'mousemove',
	'mouseover', 'mouseout', 'mouseenter', 'mouseleave', 'keydown',
	'keyup', 'keypress', 'focus', 'blur', 'change', 'input', 'submit',
	'reset', 'load', 'error', 'scroll', 'resize', 'contextmenu', 'wheel',
	'select', 'abort', 'play', 'pause', 'ended', 'timeupdate', 'toggle',
	'pointerdown', 'pointerup', 'pointermove', 'animationend', 'transitionend', 'beforeunload',
	'unload', 'popstate', 'hashchange', 'message', 'readystatechange',
	'DOMContentLoaded', 'focusin', 'focusout', 'invalid',
	'loadedmetadata', 'canplay', 'volumechange', 'playing', 'waiting',
	'seeking', 'seeked', 'progress', 'durationchange', 'loadeddata',
	'loadstart', 'canplaythrough', 'emptied', 'ratechange', 'stalled',
	'suspend']) {
	const d = {
		get() {
			const h = this[HANDLERS] && this[HANDLERS][ev];
			if (h !== undefined)
				return h;
			return handlerOf(this, ev);
		},
		set(v) {
			(this[HANDLERS] || (this[HANDLERS] = Object.create(null)))[ev] =
				typeof v === 'function' ? v : null;
		},
		configurable: true,
	};
	Object.defineProperty(Element.prototype, 'on' + ev.toLowerCase(), d);
}

/* What el.focus() focuses: el, or for a host whose root delegates focus
 * the first focusable element of its tree (an [autofocus] one first),
 * null when it has none */
function focusTarget(el) {
	const r = api.shadow(el), init = r && rootInit.get(r);
	if (!init || !init.delegatesFocus)
		return el;
	const all = query(r, '*', 0);
	const ok = (n) => {
		const s = api.shadow(n), i = s && rootInit.get(s);
		if (i && i.delegatesFocus)
			return !!focusTarget(n);
		return (/^(button|input|select|textarea)$/.test(api.name(n)) &&
			api.getAttr(n, 'disabled') === null &&
			api.getAttr(n, 'type') !== 'hidden') ||
			(api.name(n) === 'a' &&
			 api.getAttr(n, 'href') !== null) ||
			api.getAttr(n, 'tabindex') !== null ||
			/^(|true)$/.test(api.getAttr(n, 'contenteditable'));
	};
	const n = all.find((x) => api.getAttr(x, 'autofocus') !== null &&
		ok(x)) || all.find(ok);
	return n ? focusTarget(n) : null;
}

class HTMLElement extends Element {
	get title() { return api.getAttr(this, 'title') || ''; }
	set title(v) { api.setAttr(this, 'title', str(v)); }
	get innerText() { return textOf(this); }
	set innerText(v) { this.textContent = v; }
	get outerText() { return textOf(this); }
	get offsetParent() {
		if (!this.isConnected || this === document.body ||
		    this === document.documentElement)
			return null;
		if (!api.rect(this))
			return null;
		if (api.style(this, 'position') === 'fixed')
			return null;
		for (let p = api.up(this); p; p = api.up(p)) {
			if (p === this)
				break;
			if (p instanceof ShadowRoot)
				continue;
			if (api.type(p) !== S_EL)
				break;
			if (p === document.body || p === document.documentElement)
				return document.body;
			const pos = api.style(p, 'position');
			if (pos && pos !== 'static')
				return p;
			const tag = api.name(p);
			if (tag === 'td' || tag === 'th' || tag === 'table')
				return p;
		}
		return null;
	}
	get offsetTop() {
		const r = api.rect(this);
		if (!r)
			return 0;
		const p = this.offsetParent;
		if (p && p !== document.body) {
			const pr = api.rect(p);
			if (pr)
				return Math.round(r[1] - pr[1]);
		}
		return Math.round(r[1]);
	}
	get offsetLeft() {
		const r = api.rect(this);
		if (!r)
			return 0;
		const p = this.offsetParent;
		if (p && p !== document.body) {
			const pr = api.rect(p);
			if (pr)
				return Math.round(r[0] - pr[0]);
		}
		return Math.round(r[0]);
	}
	get offsetWidth() {
		const r = api.rect(this);
		return r ? Math.round(r[2]) : 0;
	}
	get offsetHeight() {
		const r = api.rect(this);
		return r ? Math.round(r[3]) : 0;
	}
	/* blur, focusout, focus, focusin; each with the other element as
	 * relatedTarget: a move inside one shadow tree stops at its host */
	focus() {
		const to = focusTarget(this);
		if (to !== this) {
			if (to)
				to.focus();
			return;
		}
		if (activeElement === this)
			return;
		const old = activeElement;
		activeElement = this;
		api.focus(this);	/* the browser types into it */
		if (old) {
			dispatch(old, new FocusEvent('blur', { composed: true,
				relatedTarget: this }));
			dispatch(old, new FocusEvent('focusout', {
				bubbles: true, composed: true,
				relatedTarget: this }));
		}
		dispatch(this, new FocusEvent('focus', { composed: true,
			relatedTarget: old }));
		dispatch(this, new FocusEvent('focusin', { bubbles: true,
			composed: true, relatedTarget: old }));
	}
	blur() {
		if (activeElement !== this)
			return;
		activeElement = null;
		api.focus(null);
		dispatch(this, new FocusEvent('blur', { composed: true }));
		dispatch(this, new FocusEvent('focusout', { bubbles: true,
			composed: true }));
	}
	click() {
		if (this.disabled)
			return;
		const ev = new MouseEvent('click', { bubbles: true,
			cancelable: true, composed: true, view: g, detail: 1 });
		if (dispatch(this, ev))
			activation(this, false);
	}
	get popover() {
		const v = api.getAttr(this, 'popover');
		if (v === null)
			return null;
		const l = v.toLowerCase();
		if (l === 'manual')
			return 'manual';
		if (l === 'hint')
			return 'hint';
		return 'auto';
	}
	set popover(v) {
		if (v === null || v === undefined)
			api.removeAttr(this, 'popover');
		else
			api.setAttr(this, 'popover', String(v));
	}
	showPopover() {
		const mode = this.popover;
		if (mode === null)
			throw new DOMException('Not a popover element', 'NotSupportedError');
		if (!this.isConnected)
			throw new DOMException('Popover element is disconnected', 'InvalidStateError');
		if (api.popoverOpen(this))
			return;
		if (mode === 'auto')
			_popoverHideAutoExcept(this);
		const bt = new ToggleEvent('beforetoggle', {
			cancelable: true, oldState: 'closed', newState: 'open',
		});
		if (!dispatch(this, bt))
			return;
		if (!this.isConnected || this.popover === null)
			return;
		api.setPopoverOpen(this, true);
		if (mode === 'auto' && !_openPopovers.includes(this))
			_openPopovers.push(this);
		addTimer(() => {
			if (api.popoverOpen(this))
				dispatch(this, new ToggleEvent('toggle', {
					oldState: 'closed', newState: 'open',
				}));
		}, 0, [], false);
	}
	hidePopover() {
		if (this.popover === null)
			throw new DOMException('Not a popover element', 'NotSupportedError');
		if (!api.popoverOpen(this))
			return;
		const bt = new ToggleEvent('beforetoggle', {
			cancelable: false, oldState: 'open', newState: 'closed',
		});
		dispatch(this, bt);
		api.setPopoverOpen(this, false);
		const idx = _openPopovers.indexOf(this);
		if (idx >= 0)
			_openPopovers.splice(idx, 1);
		addTimer(() => {
			if (!api.popoverOpen(this))
				dispatch(this, new ToggleEvent('toggle', {
					oldState: 'open', newState: 'closed',
				}));
		}, 0, [], false);
	}
	togglePopover(force) {
		if (this.popover === null)
			throw new DOMException('Not a popover element', 'NotSupportedError');
		const isOpen = api.popoverOpen(this);
		const wantOpen = force === undefined ? !isOpen : !!force;
		if (wantOpen) {
			if (!isOpen)
				this.showPopover();
		} else {
			if (isOpen)
				this.hidePopover();
		}
		return api.popoverOpen(this);
	}
}
const _openPopovers = [];
function _popoverContainsOrInvokes(pop, node) {
	for (let n = node; n; n = api.up(n)) {
		if (n === pop)
			return true;
		if (n instanceof Element && n.popoverTargetElement === pop)
			return true;
	}
	return false;
}
function _popoverHideAutoExcept(keep) {
	for (let i = _openPopovers.length - 1; i >= 0; i--) {
		const p = _openPopovers[i];
		if (!p.isConnected || !api.popoverOpen(p)) {
			_openPopovers.splice(i, 1);
			continue;
		}
		if (p === keep || _popoverContainsOrInvokes(p, keep))
			continue;
		try { p.hidePopover(); } catch (e) {}
	}
}
function _popoverLightDismiss(target) {
	for (let i = _openPopovers.length - 1; i >= 0; i--) {
		const p = _openPopovers[i];
		if (!p.isConnected || !api.popoverOpen(p)) {
			_openPopovers.splice(i, 1);
			continue;
		}
		if (_popoverContainsOrInvokes(p, target))
			break;
		try { p.hidePopover(); } catch (e) {}
	}
}
function _popoverEscapeDismiss() {
	for (let i = _openPopovers.length - 1; i >= 0; i--) {
		const p = _openPopovers[i];
		if (!p.isConnected || !api.popoverOpen(p)) {
			_openPopovers.splice(i, 1);
			continue;
		}
		try { p.hidePopover(); } catch (e) {}
		break;
	}
}
reflect(HTMLElement, ['lang', 'dir', 'accessKey', 'slot', 'nonce',
	'autocapitalize', 'enterKeyHint', 'inputMode', 'contentEditable',
	'draggable']);
reflect(HTMLElement, ['hidden', 'inert', 'spellcheck', 'translate'], 'bool');
Object.defineProperty(HTMLElement.prototype, 'tabIndex', {
	get() {
		const v = parseInt(api.getAttr(this, 'tabindex'), 10);
		return isNaN(v) ? (/^(a|button|input|select|textarea)$/
			.test(api.name(this)) ? 0 : -1) : v;
	},
	set(v) { api.setAttr(this, 'tabindex', String(v | 0)); },
	configurable: true,
});

class SVGElement extends Element {
	get ownerSVGElement() { return this.closest('svg'); }
	get className() {
		const v = api.getAttr(this, 'class') || '';
		return { baseVal: v, animVal: v };
	}
	focus() {}
	blur() {}
	getBBox() {
		const r = api.rect(this) || [0, 0, 0, 0];
		return { x: 0, y: 0, width: r[2], height: r[3] };
	}
}
/* What scripts test SVG support by (Modernizr: createSVGRect; a site
 * told it has none hides its icons), and the plain objects they give */
class SVGGraphicsElement extends SVGElement {}
class SVGGeometryElement extends SVGGraphicsElement {}
class SVGImageElement extends SVGGraphicsElement {}
class SVGGElement extends SVGGraphicsElement {}
class SVGPathElement extends SVGGeometryElement {}
class SVGCircleElement extends SVGGeometryElement {}
class SVGRectElement extends SVGGeometryElement {}
class SVGLineElement extends SVGGeometryElement {}
class SVGPolygonElement extends SVGGeometryElement {}
class SVGPolylineElement extends SVGGeometryElement {}
class SVGTextElement extends SVGGraphicsElement {}
class SVGUseElement extends SVGGraphicsElement {}
class SVGDefsElement extends SVGGraphicsElement {}
class SVGClipPathElement extends SVGElement {}
class SVGMaskElement extends SVGElement {}
class SVGSymbolElement extends SVGGraphicsElement {}
class SVGForeignObjectElement extends SVGGraphicsElement {}
class SVGSVGElement extends SVGGraphicsElement {
	createSVGRect() { return new DOMRect(0, 0, 0, 0); }
	createSVGPoint() {
		return { x: 0, y: 0, matrixTransform() { return this; } };
	}
	createSVGMatrix() {
		return { a: 1, b: 0, c: 0, d: 1, e: 0, f: 0,
			multiply() { return this; }, inverse() { return this; },
			translate() { return this; }, scale() { return this; },
			rotate() { return this; } };
	}
	createSVGNumber() { return { value: 0 }; }
	createSVGLength() { return { value: 0, valueInSpecifiedUnits: 0 }; }
	createSVGTransform() { return { matrix: this.createSVGMatrix() }; }
	getCTM() { return this.createSVGMatrix(); }
	getScreenCTM() { return this.createSVGMatrix(); }
	get viewBox() {
		const v = (api.getAttr(this, 'viewBox') || '').trim()
			.split(/[\s,]+/).map(Number);
		const b = { x: v[0] || 0, y: v[1] || 0, width: v[2] || 0,
			height: v[3] || 0 };
		return { baseVal: b, animVal: b };
	}
}
class MathMLElement extends Element {}

/* HTML element classes, by tag */
const CLASSES = {};
function html(name, tags, body, base = HTMLElement) {
	const cls = body ? body(base) : class extends base {};
	Object.defineProperty(cls, 'name', { value: name });
	for (const t of tags)
		CLASSES[t] = cls;
	g[name] = cls;
	return cls;
}

/* An id in el's tree: its shadow tree's, else the document's */
function byIdOf(el, id) {
	const r = rootOf(el);
	return (r instanceof ShadowRoot ? r : document).getElementById(id);
}

function formOf(el) {
	const id = api.getAttr(el, 'form');
	if (id !== null)
		return byIdOf(el, id);
	return el.closest('form');
}

html('HTMLAnchorElement', ['a'], (B) => class extends B {
	toString() { return this.href; }
});
reflect(HTMLAnchorElement, ['href'], 'url');
reflect(HTMLAnchorElement, ['target', 'download', 'rel', 'hreflang',
	'type', 'referrerPolicy', 'ping', 'name']);
html('HTMLAreaElement', ['area']);
reflect(HTMLAreaElement, ['href'], 'url');
for (const C of [HTMLAnchorElement, HTMLAreaElement])
	for (const k of ['protocol', 'host', 'hostname', 'port', 'pathname',
		'search', 'hash', 'origin', 'username', 'password'])
		Object.defineProperty(C.prototype, k, {
			get() {
				try {
					return new URL(this.href)[k];
				} catch (e) {
					return '';
				}
			},
			set(v) {
				try {
					const u = new URL(this.href);
					u[k] = v;
					this.setAttribute('href', u.href);
				} catch (e) { /* ignore */ }
			},
			configurable: true,
		});
Object.defineProperty(HTMLAnchorElement.prototype, 'text', {
	get() { return this.textContent; },
	set(v) { this.textContent = v; },
});

/* Does el have a listener or a handler for type? */
function listens(el, type) {
	const l = el[LISTENERS], h = el[HANDLERS];
	return !!((l && l[type] && l[type].length) || (h && h[type]) ||
		api.getAttr(el, 'on' + type) !== null);
}

html('HTMLImageElement', ['img'], (B) => class extends B {
	/* false from src set to its load or error; an image no script
	 * waits for is said loaded (see _loadOnSrc()) */
	get complete() { return !this._pending && !this._loading; }
	/* the image's own size once known (a script's load, or the
	 * page's), else what the layout gave it */
	get naturalWidth() {
		const s = this._img || api.c2dSize(this);
		return s ? s[0] : this._img === false ? 0 : this.width;
	}
	get naturalHeight() {
		const s = this._img || api.c2dSize(this);
		return s ? s[1] : this._img === false ? 0 : this.height;
	}
	get width() {
		const r = api.rect(this);
		return r ? Math.round(r[2]) :
			parseInt(api.getAttr(this, 'width'), 10) || 0;
	}
	set width(v) { api.setAttr(this, 'width', String(v | 0)); }
	get height() {
		const r = api.rect(this);
		return r ? Math.round(r[3]) :
			parseInt(api.getAttr(this, 'height'), 10) || 0;
	}
	set height(v) { api.setAttr(this, 'height', String(v | 0)); }
	get currentSrc() { return this.src; }
	set src(v) {
		api.setAttr(this, 'src', str(v));
		this._loadOnSrc();
	}
	get src() {
		const v = api.getAttr(this, 'src');
		return v === null ? '' : api.resolve(document.baseURI, v) || v;
	}
	/*
	 * The engine fetches the images it paints, when it paints them.
	 * One a script waits for (a load or error listener) or draws on
	 * a canvas is fetched for the script, to tell when it came and
	 * give its pixels; the others are said loaded at once and cost
	 * no request (tracking pixels).
	 */
	_loadOnSrc() {
		const gen = this._gen = (this._gen || 0) + 1;
		this._img = undefined;
		this._loading = false;
		this._pending = true;
		addTimer(() => {
			if (gen !== this._gen)
				return;
			this._pending = false;
			if (listens(this, 'load') || listens(this, 'error'))
				this._load();
			else if (!this._loading)
				dispatch(this, new Event('load'));
		}, 0, [], false);
	}
	/* Fetch and decode it now, then load or error; once per src */
	_load() {
		/* an empty src is the page's own address once resolved: no
		 * browser asks for it, the image is an error */
		const gen = this._gen = this._gen || 1;
		const url = api.getAttr(this, 'src') ? this.src : '';
		if (this._loading || this._img !== undefined)
			return;
		const done = (size) => {
			if (gen !== this._gen)
				return;
			this._loading = false;
			this._img = size || false;
			dispatch(this, new Event(size ? 'load' : 'error'));
		};
		this._loading = true;
		const local = url && /^(data|blob):/i.test(url) && localURL(url);
		if (!url || local || /^(data|blob):/i.test(url)) {
			/* bytes the page has already */
			addTimer(() => done(local && local.body.length ?
				api.c2dImage(this, bufferOf(local.body)) : null), 0, [],
				false);
			return;
		}
		/* as browsers do: no-cors with credentials, or CORS when the
		 * crossorigin attribute asks (R_INCLUDE 2, R_NO_CORS 4) */
		const co = api.getAttr(this, 'crossorigin');
		const mode = co === null ? 6 : /^use-credentials$/i.test(co) ? 2 : 0;
		const id = api.requestAsync('GET', url, null, null, mode, true);
		out.set(id, (ok) => done(ok ? api.c2dImage(this, id) : null));
	}
	/*
	 * A canvas is to draw it. An image the page shows is the engine's:
	 * where its bytes came from is not known there (a redirection may
	 * have left the origin), so a canvas that draws it may not be
	 * read back. One a script may read (of the page's origin, or with
	 * a crossorigin attribute and the server's consent) is asked for
	 * again, here and now: the HTTP cache has it as a rule. Once a src.
	 */
	_own() {
		const url = api.getAttr(this, 'src') ? this.src : '';
		if (this._img !== undefined || this._loading || this._pending ||
		    this._asked === url || !url || /^data:/i.test(url) ||
		    !api.c2dSize(this))
			return;
		this._asked = url;
		let body = null;
		if (/^blob:/i.test(url)) {
			const l = localURL(url);
			body = l && bufferOf(l.body);
		} else {
			const co = api.getAttr(this, 'crossorigin');
			let same = false;
			try {
				same = new URL(url).origin === location.origin;
			} catch (e) {}
			if (co === null && !same)
				return;
			const r = api.request('GET', url, null, null, co === null ? 6 :
				/^use-credentials$/i.test(co) ? 2 : 0);
			if (r && !r.opaque && r.status >= 200 && r.status <= 299)
				body = r.body;
		}
		const size = body && body.byteLength ?
			api.c2dImage(this, body) : null;
		if (size)
			this._img = size;
	}
	/* decode(): for a script that draws it next */
	decode() {
		if (this._img === undefined && !api.c2dSize(this) && this.src)
			this._load();
		if (!this._loading)
			return this._img === false ? Promise.reject(new DOMException(
				'not an image', 'EncodingError')) : Promise.resolve();
		return new Promise((ok, no) => {
			this.addEventListener('load', () => ok(), { once: true });
			this.addEventListener('error', () => no(new DOMException(
				'not an image', 'EncodingError')), { once: true });
		});
	}
});
reflect(HTMLImageElement, ['alt', 'srcset', 'sizes', 'crossOrigin',
	'useMap', 'loading', 'decoding', 'referrerPolicy', 'name']);
reflect(HTMLImageElement, ['isMap'], 'bool');

html('HTMLScriptElement', ['script'], (B) => class extends B {
	get text() { return this.textContent; }
	set text(v) { this.textContent = v; }
});
reflect(HTMLScriptElement, ['src'], 'url');
reflect(HTMLScriptElement, ['type', 'charset', 'crossOrigin', 'integrity',
	'referrerPolicy', 'event', 'htmlFor']);
reflect(HTMLScriptElement, ['async', 'defer', 'noModule'], 'bool');
HTMLScriptElement.supports = (t) => t === 'classic' || t === 'module' || t === 'importmap';

/*
 * The CSS object model, what scripts read of it: a style element's
 * sheet with its rules as objects (their text, selector, declarations,
 * the rules of a group), insertRule() and deleteRule(), and sheets made
 * by `new CSSStyleSheet()`. The engine keeps no such objects: the rules
 * are cut out of the element's text when asked, and a change writes
 * the text back. Modernizr decides whether @font-face exists by
 * reading a rule back (python.org hid its icons without it).
 */
function cssSplit(text) {
	const out = [];
	let depth = 0, start = 0, q = null;
	for (let i = 0; i < text.length; i++) {
		const c = text[i];
		if (q) {
			if (c === '\\')
				i++;
			else if (c === q)
				q = null;
		} else if (c === '"' || c === "'") {
			q = c;
		} else if (c === '/' && text[i + 1] === '*') {
			const e = text.indexOf('*/', i + 2);
			i = e < 0 ? text.length : e + 1;
		} else if (c === '{') {
			depth++;
		} else if (c === '}') {
			if (depth > 0 && !--depth) {
				out.push(text.slice(start, i + 1));
				start = i + 1;
			}
		} else if (c === ';' && !depth) {
			out.push(text.slice(start, i + 1));
			start = i + 1;
		}
	}
	return out.map((r) => r.replace(/\/\*[^]*?\*\//g, '').trim())
		.filter((r) => r && r !== ';');
}

/* The declarations of a block, cut at the semicolons that are not in
 * a string nor in parentheses (url(data:image/png;base64,...)) */
function cssDecls(body, map) {
	let depth = 0, start = 0, q = null;
	const put = (d) => {
		const i = d.indexOf(':');
		if (i > 0)
			map.set(d.slice(0, i).trim().toLowerCase(),
				d.slice(i + 1).trim());
	};
	for (let i = 0; i < body.length; i++) {
		const c = body[i];
		if (q) {
			if (c === '\\')
				i++;
			else if (c === q)
				q = null;
		} else if (c === '"' || c === "'") {
			q = c;
		} else if (c === '(') {
			depth++;
		} else if (c === ')') {
			if (depth)
				depth--;
		} else if (c === ';' && !depth) {
			put(body.slice(start, i));
			start = i + 1;
		}
	}
	put(body.slice(start));
	return map;
}

class CSSRule {
	constructor(text, sheet, parent) {
		const at = /^@(-[a-z]+-)?([a-z-]+)/i.exec(text);
		const open = text.indexOf('{');
		this._text = text;
		this.parentStyleSheet = sheet;
		this.parentRule = parent || null;
		this._head = (open < 0 ? text : text.slice(0, open)).trim();
		this._body = open < 0 ? '' : text.slice(open + 1,
			text.lastIndexOf('}'));
		this.type = !at ? 1 : ({ import: 3, media: 4, 'font-face': 5,
			page: 6, keyframes: 7, namespace: 10, supports: 12,
			layer: 0, container: 0 })[at[2].toLowerCase()] || 0;
	}
	get cssText() { return this._text; }
	set cssText(v) {}
	get selectorText() { return this.type === 1 ? this._head : undefined; }
	get conditionText() { return this._head.replace(/^@[a-z-]+\s*/i, ''); }
	get name() { return this.conditionText; }
	get media() {
		const t = this.conditionText;
		return { mediaText: t, length: t ? 1 : 0, 0: t };
	}
	get cssRules() {
		if (this.type === 1 || this.type === 5 || this.type === 3)
			return list([]);
		if (!this._rules)
			this._rules = list(cssSplit(this._body).map((r) =>
				new CSSRule(r, this.parentStyleSheet, this)));
		return this._rules;
	}
	get style() {
		if (this._style)
			return this._style;
		const map = cssDecls(this._body, new Map());
		const rule = this;
		const sync = () => {
			rule._body = [...map].map(([k, v]) => k + ': ' + v).join('; ');
			rule._text = rule._head + ' { ' + rule._body + ' }';
			rule._changed();
		};
		const dash = (k) => k.replace(/[A-Z]/g, (c) => '-' + c.toLowerCase());
		const api_ = {
			getPropertyValue: (k) => (map.get(String(k).toLowerCase()) || '')
				.replace(/\s*!important$/, ''),
			getPropertyPriority: (k) => /!important$/.test(map.get(
				String(k).toLowerCase()) || '') ? 'important' : '',
			setProperty: (k, v, pr) => {
				if (v === '' || v == null)
					map.delete(String(k).toLowerCase());
				else
					map.set(String(k).toLowerCase(), String(v) +
						(pr ? ' !important' : ''));
				sync();
			},
			removeProperty: (k) => {
				const o = api_.getPropertyValue(k);
				map.delete(String(k).toLowerCase());
				sync();
				return o;
			},
			item: (i) => [...map.keys()][i] || '',
		};
		this._style = new Proxy(api_, {
			get(t, k) {
				if (k in t || typeof k !== 'string')
					return t[k];
				if (k === 'cssText')
					return rule._body.trim();
				if (k === 'length')
					return map.size;
				if (/^\d+$/.test(k))
					return t.item(Number(k));
				return t.getPropertyValue(k === 'cssFloat' ? 'float' :
					dash(k));
			},
			set(t, k, v) {
				if (k === 'cssText') {
					map.clear();
					cssDecls(String(v), map);
					sync();
				} else if (typeof k === 'string') {
					t.setProperty(k === 'cssFloat' ? 'float' : dash(k), v);
				}
				return true;
			},
		});
		return this._style;
	}
	/* its text changed: the groups around it are written again from
	 * their rules, then the sheet */
	_changed() {
		for (let p = this.parentRule; p; p = p.parentRule) {
			p._body = p.cssRules.map((x) => x._text).join('\n');
			p._text = p._head + ' {\n' + p._body + '\n}';
		}
		if (this.parentStyleSheet)
			this.parentStyleSheet._write();
	}
	insertRule(r, i) {
		const rules = this.cssRules;
		i = i === undefined ? 0 : i;
		rules.splice(i, 0, new CSSRule(String(r).trim(),
			this.parentStyleSheet, this));
		this._body = rules.map((x) => x._text).join('\n');
		this._text = this._head + ' {\n' + this._body + '\n}';
		this._changed();
		return i;
	}
	deleteRule(i) {
		this.cssRules.splice(i, 1);
		this._body = this.cssRules.map((x) => x._text).join('\n');
		this._text = this._head + ' {\n' + this._body + '\n}';
		this._changed();
	}
}
for (const [k, v] of [['STYLE_RULE', 1], ['CHARSET_RULE', 2],
	['IMPORT_RULE', 3], ['MEDIA_RULE', 4], ['FONT_FACE_RULE', 5],
	['PAGE_RULE', 6], ['KEYFRAMES_RULE', 7], ['KEYFRAME_RULE', 8],
	['NAMESPACE_RULE', 10], ['SUPPORTS_RULE', 12]]) {
	CSSRule[k] = v;
	CSSRule.prototype[k] = v;
}

class CSSStyleSheet {
	/* owner: a <style> element, or none for a constructed sheet */
	constructor(o) {
		this.ownerNode = o instanceof Node ? o : null;
		this._own = this.ownerNode ? null : '';
		this._seen = null;
		this.disabled = false;
		this.href = null;
		this.title = null;
		this.type = 'text/css';
		this.parentStyleSheet = null;
		this.ownerRule = null;
		this.media = { mediaText: (o && !(o instanceof Node) && o.media) ||
			'', length: 0 };
	}
	_read() {
		return this.ownerNode ? this.ownerNode.textContent : this._own;
	}
	get cssRules() {
		const t = this._read();
		if (t !== this._seen) {
			this._seen = t;
			this._rules = list(cssSplit(t).map((r) => new CSSRule(r, this)));
		}
		return this._rules;
	}
	get rules() { return this.cssRules; }
	/* the rules back into the text the engine reads */
	_write() {
		const t = this._rules.map((r) => r._text).join('\n');
		this._seen = t;
		if (this.ownerNode)
			this.ownerNode.textContent = t;
		else
			this._own = t;
		for (const el of this._adopted || [])
			el.textContent = t;
		/* the roots that still have it; the others go */
		const set = sheetRoots.get(this);
		for (const w of set || []) {
			const r = w.deref();
			if (r && sheetsOf(r).list.includes(this))
				syncRoot(r);
			else
				set.delete(w);
		}
	}
	insertRule(r, i) {
		const rules = this.cssRules;
		i = i === undefined ? 0 : i;
		if (i > rules.length)
			throw new DOMException('index out of range',
				'IndexSizeError');
		r = String(r).trim();
		if (this.ownerNode && i === rules.length && !this._adopted) {
			/* at the end: the text grows, the rest is not written
			 * again */
			this.ownerNode.textContent += '\n' + r;
			this._seen = this.ownerNode.textContent;
			rules.push(new CSSRule(r, this));
			return i;
		}
		rules.splice(i, 0, new CSSRule(r, this));
		this._write();
		return i;
	}
	deleteRule(i) {
		this.cssRules.splice(i, 1);
		this._write();
	}
	addRule(sel, decl, i) {
		this.insertRule(sel + ' { ' + decl + ' }', i === undefined ?
			this.cssRules.length : i);
		return -1;
	}
	removeRule(i) { this.deleteRule(i || 0); }
	replaceSync(text) {
		this._rules = list(cssSplit(String(text)).map((r) =>
			new CSSRule(r, this)));
		this._write();
	}
	replace(text) {
		this.replaceSync(text);
		return Promise.resolve(this);
	}
}

/* document.adoptedStyleSheets: each sheet as a style element of its
 * own at the end of the head, kept in step with the sheet; push() and
 * the like change it too (adoptedView, always the same object), as an
 * ObservableArray */
const adoptedSheets = [], adoptedEls = [];
const adoptedView = sheetView(adoptedSheets, adoptSheets);
function adoptSheets(v) {
	if (v.some((s) => !(s instanceof CSSStyleSheet)))
		throw new TypeError('not a CSSStyleSheet');
	for (const el of adoptedEls)
		el.remove();
	adoptedEls.length = adoptedSheets.length = 0;
	adoptedSheets.push(...v);
	for (const s of v) {
		const el = document.createElement('style');
		el.textContent = s._read();
		s._adopted = [el];
		adoptedEls.push(el);
		(document.head || document.documentElement).appendChild(el);
	}
}

const sheetOf = new WeakMap();
function styleSheet(el) {
	let s = sheetOf.get(el);
	if (!s)
		sheetOf.set(el, s = new CSSStyleSheet(el));
	return s;
}

html('HTMLLinkElement', ['link'], (B) => class extends B {
	get relList() { return new DOMTokenList(this, 'rel'); }
	get sheet() { return null; }
});
reflect(HTMLLinkElement, ['href'], 'url');
reflect(HTMLLinkElement, ['rel', 'media', 'type', 'as', 'crossOrigin',
	'hreflang', 'integrity', 'sizes', 'referrerPolicy']);
reflect(HTMLLinkElement, ['disabled'], 'bool');
html('HTMLStyleElement', ['style'], (B) => class extends B {
	get sheet() { return this.isConnected ? styleSheet(this) : null; }
});
reflect(HTMLStyleElement, ['media', 'type']);
html('HTMLMetaElement', ['meta']);
reflect(HTMLMetaElement, ['name', 'content', 'charset', 'media',
	['httpEquiv', 'http-equiv']]);
html('HTMLBaseElement', ['base']);
reflect(HTMLBaseElement, ['href'], 'url');
reflect(HTMLBaseElement, ['target']);
html('HTMLTitleElement', ['title'], (B) => class extends B {
	get text() { return this.textContent; }
	set text(v) { this.textContent = v; }
});
html('HTMLHtmlElement', ['html']);
html('HTMLHeadElement', ['head']);
html('HTMLBodyElement', ['body']);
html('HTMLDivElement', ['div']);
html('HTMLSpanElement', ['span']);
html('HTMLParagraphElement', ['p']);
html('HTMLHeadingElement', ['h1', 'h2', 'h3', 'h4', 'h5', 'h6']);
html('HTMLBRElement', ['br']);
html('HTMLHRElement', ['hr']);
html('HTMLPreElement', ['pre', 'listing', 'xmp']);
html('HTMLQuoteElement', ['q', 'blockquote']);
html('HTMLUListElement', ['ul']);
html('HTMLOListElement', ['ol']);
reflect(HTMLOListElement, ['start'], 'int');
reflect(HTMLOListElement, ['reversed'], 'bool');
html('HTMLLIElement', ['li']);
html('HTMLDListElement', ['dl']);
html('HTMLTableElement', ['table'], (B) => class extends B {
	get rows() {
		return list([...this.querySelectorAll('tr')]
			.filter((r) => r.closest('table') === this));
	}
	get tBodies() {
		return list([...this.children]
			.filter((e) => e.localName === 'tbody'));
	}
	get tHead() {
		return [...this.children].find((e) => e.localName === 'thead') ||
			null;
	}
	get tFoot() {
		return [...this.children].find((e) => e.localName === 'tfoot') ||
			null;
	}
	get caption() {
		return [...this.children].find((e) =>
			e.localName === 'caption') || null;
	}
});
html('HTMLTableSectionElement', ['thead', 'tbody', 'tfoot'], (B) =>
	class extends B {
	get rows() { return this.children; }
});
html('HTMLTableRowElement', ['tr'], (B) => class extends B {
	get cells() { return this.children; }
	get rowIndex() {
		const t = this.closest('table');
		return t ? [...t.querySelectorAll('tr')].indexOf(this) : -1;
	}
});
html('HTMLTableCellElement', ['td', 'th'], (B) => class extends B {
	get cellIndex() {
		const p = this.parentElement;
		return p ? [...p.children].indexOf(this) : -1;
	}
});
reflect(HTMLTableCellElement, ['colSpan', 'rowSpan'], 'int');
html('HTMLTableColElement', ['col', 'colgroup']);
html('HTMLTableCaptionElement', ['caption']);
html('HTMLIFrameElement', ['iframe'], (B) => class extends B {
	get contentWindow() {
		if (!this.isConnected)
			return null;
		if (isBlankIframe(this))
			return blankFrameFor(this).win;
		if (!api.frameWin)
			return null;
		const id = api.frameWin(this);
		return id ? windowProxyFor(id) : null;
	}
	get contentDocument() {
		if (!this.isConnected)
			return null;
		if (isBlankIframe(this))
			return blankFrameFor(this).doc;
		return null;
	}
});
reflect(HTMLIFrameElement, ['src'], 'url');
reflect(HTMLIFrameElement, ['name', 'width', 'height', 'allow',
	'loading', 'srcdoc', 'referrerPolicy']);
/*
 * The 2D canvas. C holds each canvas' bitmap, path, clip and transform
 * and draws (api.c2d(), soie/canvas.h); the rest of the context's
 * state lives here, where save() and restore() copy it, and is told to
 * C before a call that draws when it changed.
 */
const C2D = { RESET: 0, SAVE: 1, RESTORE: 2, TRANSFORM: 3, STATE: 4, COLOR: 5,
	GRADIENT: 6, BEGIN: 7, MOVE: 8, LINE: 9, QUAD: 10, CUBIC: 11, ARC: 12,
	ARC_TO: 13, RECT: 14, ROUND_RECT: 15, CLOSE: 16, FILL: 17, STROKE: 18,
	CLIP: 19, CLEAR_RECT: 20, FILL_RECT: 21, STROKE_RECT: 22, IN_PATH: 23,
	IN_STROKE: 24, SWAP_PATH: 25, TAINTED: 26 };
const C2D_OPS = ['source-over', 'source-in', 'source-out', 'source-atop',
	'destination-over', 'destination-in', 'destination-out',
	'destination-atop', 'lighter', 'copy', 'xor', 'multiply', 'screen',
	'overlay', 'darken', 'lighten', 'color-dodge', 'color-burn',
	'hard-light', 'soft-light', 'difference', 'exclusion', 'hue',
	'saturation', 'color', 'luminosity'];
const C2D_CAPS = ['butt', 'round', 'square'];
const C2D_JOINS = ['miter', 'round', 'bevel'];
const C2D_ALIGNS = ['start', 'end', 'left', 'right', 'center'];
const C2D_BASELINES = ['alphabetic', 'top', 'hanging', 'middle',
	'ideographic', 'bottom'];
const C2D_KEY = Symbol('2d');
const finite = (...a) => a.every(Number.isFinite);

/* A color for C and as fillStyle reads back: "#rrggbb", or rgba() */
const c2dColors = new Map();
function c2dColor(el, v) {
	v = String(v);
	let c = c2dColors.get(v);
	if (c !== undefined)
		return c;
	const n = api.c2dColor(el, v);
	if (n === null) {
		c = null;
	} else {
		const a = n & 255, h = (x) => (x < 16 ? '0' : '') + x.toString(16);
		let t = Math.round(a / 255 * 100) / 100;
		if (Math.round(t * 255) !== a)
			t = Math.round(a / 255 * 1000) / 1000;
		c = { n, css: a === 255 ? '#' + h(n >>> 24) + h(n >>> 16 & 255) +
			h(n >>> 8 & 255) : 'rgba(' + (n >>> 24) + ', ' +
			(n >>> 16 & 255) + ', ' + (n >>> 8 & 255) + ', ' + t + ')' };
	}
	/* currentcolor is each canvas' own */
	if (!/currentcolor/i.test(v)) {
		if (c2dColors.size > 500)
			c2dColors.clear();
		c2dColors.set(v, c);
	}
	return c;
}
const C2D_BLACK = { n: 255, css: '#000000' };
const C2D_CLEAR = { n: 0, css: 'rgba(0, 0, 0, 0)' };

/* a b c d e f, as CSS's matrix(): m then t */
function c2dMul(m, t) {
	return [m[0] * t[0] + m[2] * t[1], m[1] * t[0] + m[3] * t[1],
		m[0] * t[2] + m[2] * t[3], m[1] * t[2] + m[3] * t[3],
		m[0] * t[4] + m[2] * t[5] + m[4], m[1] * t[4] + m[3] * t[5] + m[5]];
}

class DOMMatrixReadOnly {
	constructor(init) {
		let v = [1, 0, 0, 1, 0, 0];
		if (Array.isArray(init) || ArrayBuffer.isView(init)) {
			if (init.length === 6)
				v = Array.from(init, Number);
			else if (init.length === 16)
				v = [init[0], init[1], init[4], init[5], init[12],
					init[13]].map(Number);
			else
				throw new TypeError('6 or 16 numbers make a matrix');
		} else if (init && typeof init === 'object') {
			v = c2dInit(init);
		}
		[this.a, this.b, this.c, this.d, this.e, this.f] = v;
	}
	get m11() { return this.a; }
	get m12() { return this.b; }
	get m21() { return this.c; }
	get m22() { return this.d; }
	get m41() { return this.e; }
	get m42() { return this.f; }
	get is2D() { return true; }
	get isIdentity() {
		return this.a === 1 && !this.b && !this.c && this.d === 1 &&
			!this.e && !this.f;
	}
	_v() { return [this.a, this.b, this.c, this.d, this.e, this.f]; }
	multiply(o) { return new DOMMatrix(c2dMul(this._v(), c2dInit(o))); }
	translate(x = 0, y = 0) {
		return new DOMMatrix(c2dMul(this._v(), [1, 0, 0, 1, +x, +y]));
	}
	scale(x = 1, y = x) {
		return new DOMMatrix(c2dMul(this._v(), [+x, 0, 0, +y, 0, 0]));
	}
	rotate(deg = 0) {
		const r = deg * Math.PI / 180, c = Math.cos(r), s = Math.sin(r);
		return new DOMMatrix(c2dMul(this._v(), [c, s, -s, c, 0, 0]));
	}
	inverse() {
		const [a, b, c, d, e, f] = this._v(), det = a * d - b * c;
		if (!det)
			return new DOMMatrix([NaN, NaN, NaN, NaN, NaN, NaN]);
		return new DOMMatrix([d / det, -b / det, -c / det, a / det,
			(c * f - d * e) / det, (b * e - a * f) / det]);
	}
	transformPoint(p = {}) {
		const x = +p.x || 0, y = +p.y || 0;
		return { x: this.a * x + this.c * y + this.e,
			y: this.b * x + this.d * y + this.f, z: 0, w: 1 };
	}
	toFloat32Array() { return new Float32Array(this._m16()); }
	toFloat64Array() { return new Float64Array(this._m16()); }
	_m16() {
		return [this.a, this.b, 0, 0, this.c, this.d, 0, 0, 0, 0, 1, 0,
			this.e, this.f, 0, 1];
	}
	toString() { return 'matrix(' + this._v().join(', ') + ')'; }
}
class DOMMatrix extends DOMMatrixReadOnly {}
/* A DOMMatrixInit's six numbers */
function c2dInit(o = {}) {
	const n = (a, b, d) => o[a] !== undefined ? +o[a] :
		o[b] !== undefined ? +o[b] : d;
	return [n('a', 'm11', 1), n('b', 'm12', 0), n('c', 'm21', 0),
		n('d', 'm22', 1), n('e', 'm41', 0), n('f', 'm42', 0)];
}

class CanvasGradient {
	constructor(key, el, kind, geom) {
		if (key !== C2D_KEY)
			throw new TypeError('Illegal constructor');
		this._el = el;
		this._kind = kind;
		this._geom = geom;
		this._stops = [];
		this._v = 0;
	}
	addColorStop(offset, color) {
		offset = +offset;
		if (!(offset >= 0 && offset <= 1))
			throw new DOMException('offset out of 0 to 1',
				'IndexSizeError');
		const c = c2dColor(this._el, color);
		if (!c)
			throw new DOMException('not a color', 'SyntaxError');
		/* by offset, in the order given when equal */
		let i = this._stops.length;
		while (i > 0 && this._stops[i - 1][0] > offset)
			i--;
		this._stops.splice(i, 0, [offset, c.n >>> 24, c.n >>> 16 & 255,
			c.n >>> 8 & 255, c.n & 255]);
		this._v++;
	}
}

class CanvasPattern {
	constructor(key, src, rep) {
		if (key !== C2D_KEY)
			throw new TypeError('Illegal constructor');
		this._src = src;
		this._rep = rep;
	}
	setTransform() {}
}

/* What measureText() gives: plain numbers, but the ink's box, which
 * costs the glyphs' outlines and is asked for when read */
class TextMetrics {
	_ink(i) { return (this._box || (this._box = this._get()))[i]; }
	get actualBoundingBoxLeft() { return this._ink(0); }
	get actualBoundingBoxRight() { return this._ink(1); }
	get actualBoundingBoxAscent() { return this._ink(2); }
	get actualBoundingBoxDescent() { return this._ink(3); }
}

class ImageData {
	constructor(a, b, c) {
		if (a instanceof Uint8ClampedArray) {
			const w = b >>> 0, n = a.length / 4;
			if (!n || n % 1)
				throw new DOMException('not four bytes a pixel',
					'InvalidStateError');
			const h = c === undefined ? n / w : c >>> 0;
			if (!w || n % w || h !== n / w)
				throw new DOMException('not width x height pixels',
					'IndexSizeError');
			this._set(a, w, h);
		} else {
			const w = a >>> 0, h = b >>> 0;
			if (!w || !h)
				throw new DOMException('no pixels', 'IndexSizeError');
			if (w * h > 64 << 20)
				throw new RangeError('too many pixels');
			this._set(new Uint8ClampedArray(w * h * 4), w, h);
		}
	}
	_set(data, width, height) {
		for (const [k, value] of Object.entries({ data, width, height,
			colorSpace: 'srgb' }))
			Object.defineProperty(this, k, { value, enumerable: true });
	}
}

/* A path's calls, the same for a context (drawn at once: _op() is C)
 * and a Path2D (kept: _op() notes them) */
const pathMethods = {
	closePath() { this._op(C2D.CLOSE); },
	moveTo(x, y) { this._op(C2D.MOVE, +x, +y); },
	lineTo(x, y) { this._op(C2D.LINE, +x, +y); },
	quadraticCurveTo(a, b, x, y) { this._op(C2D.QUAD, +a, +b, +x, +y); },
	bezierCurveTo(a, b, c, d, x, y) {
		this._op(C2D.CUBIC, +a, +b, +c, +d, +x, +y);
	},
	rect(x, y, w, h) { this._op(C2D.RECT, +x, +y, +w, +h); },
	arcTo(a, b, c, d, r) {
		if (finite(+a, +b, +c, +d, +r) && r < 0)
			throw new DOMException('negative radius', 'IndexSizeError');
		this._op(C2D.ARC_TO, +a, +b, +c, +d, +r);
	},
	arc(x, y, r, a0, a1, ccw) {
		if (finite(+x, +y, +r, +a0, +a1) && r < 0)
			throw new DOMException('negative radius', 'IndexSizeError');
		this._op(C2D.ARC, +x, +y, +r, +r, 0, +a0, +a1, ccw ? 1 : 0);
	},
	ellipse(x, y, rx, ry, rot, a0, a1, ccw) {
		if (finite(+x, +y, +rx, +ry, +rot, +a0, +a1) && (rx < 0 || ry < 0))
			throw new DOMException('negative radius', 'IndexSizeError');
		this._op(C2D.ARC, +x, +y, +rx, +ry, +rot, +a0, +a1, ccw ? 1 : 0);
	},
	roundRect(x, y, w, h, radii = 0) {
		/* each a number or a point: [x, y] */
		let r = Array.from(Array.isArray(radii) ? radii : [radii], (v) =>
			typeof v === 'object' && v ? [v.x === undefined ? 0 : +v.x,
				v.y === undefined ? 0 : +v.y] : [+v, +v]);
		if (!r.length || r.length > 4)
			throw new RangeError('1 to 4 radii');
		if (r.some((v) => v[0] < 0 || v[1] < 0))
			throw new RangeError('negative radius');
		/* top left, top right, bottom right, bottom left */
		r = r.length === 1 ? [r[0], r[0], r[0], r[0]] :
			r.length === 2 ? [r[0], r[1], r[0], r[1]] :
			r.length === 3 ? [r[0], r[1], r[2], r[1]] : r;
		this._op(C2D.ROUND_RECT, +x, +y, +w, +h, ...r.flat());
	},
};

/* An SVG path's data as path calls on p */
function svgPath(p, d) {
	const re = /([MmLlHhVvCcSsQqTtAaZz])|([-+]?(?:\d+\.?\d*|\.\d+)(?:[eE][-+]?\d+)?)/g;
	const need = { m: 2, l: 2, h: 1, v: 1, c: 6, s: 4, q: 4, t: 2, a: 7, z: 0 };
	let cmd = '', a = [], x = 0, y = 0, sx = 0, sy = 0, px = 0, py = 0,
		last = '', m;
	const run = () => {
		const k = cmd.toLowerCase(), rel = cmd === k && k !== 'z';
		const ox = rel ? x : 0, oy = rel ? y : 0;
		if (k === 'm') {
			p.moveTo(x = sx = a[0] + ox, y = sy = a[1] + oy);
			cmd = rel ? 'l' : 'L';
		} else if (k === 'l') {
			p.lineTo(x = a[0] + ox, y = a[1] + oy);
		} else if (k === 'h') {
			p.lineTo(x = a[0] + ox, y);
		} else if (k === 'v') {
			p.lineTo(x, y = a[0] + oy);
		} else if (k === 'c' || k === 's') {
			const s = k === 's';
			const x1 = s ? (/[cs]/.test(last) ? 2 * x - px : x) : a[0] + ox;
			const y1 = s ? (/[cs]/.test(last) ? 2 * y - py : y) : a[1] + oy;
			const i = s ? 0 : 2;
			px = a[i] + ox;
			py = a[i + 1] + oy;
			p.bezierCurveTo(x1, y1, px, py, x = a[i + 2] + ox,
				y = a[i + 3] + oy);
		} else if (k === 'q' || k === 't') {
			const t = k === 't';
			px = t ? (/[qt]/.test(last) ? 2 * x - px : x) : a[0] + ox;
			py = t ? (/[qt]/.test(last) ? 2 * y - py : y) : a[1] + oy;
			const i = t ? 0 : 2;
			p.quadraticCurveTo(px, py, x = a[i] + ox, y = a[i + 1] + oy);
		} else if (k === 'a') {
			svgArc(p, x, y, a[0], a[1], a[2], a[3], a[4], a[5] + ox,
				a[6] + oy);
			x = a[5] + ox;
			y = a[6] + oy;
		} else if (k === 'z') {
			p.closePath();
			x = sx;
			y = sy;
		}
		last = k;
		a = [];
	};
	while ((m = re.exec(d))) {
		if (m[1]) {
			cmd = m[1];
			a = [];
			if (/z/i.test(cmd))
				run();
		} else if (cmd) {
			a.push(+m[2]);
			if (a.length === need[cmd.toLowerCase()])
				run();
		}
	}
}

/* SVG's arc from (x0, y0) to (x, y) as an ellipse() (SVG 2, B.2.4) */
function svgArc(p, x0, y0, rx, ry, rot, large, sweep, x, y) {
	rx = Math.abs(rx);
	ry = Math.abs(ry);
	if (!rx || !ry || (x0 === x && y0 === y)) {
		p.lineTo(x, y);
		return;
	}
	const phi = rot * Math.PI / 180, cp = Math.cos(phi), sp = Math.sin(phi);
	const dx = (x0 - x) / 2, dy = (y0 - y) / 2;
	const x1 = cp * dx + sp * dy, y1 = -sp * dx + cp * dy;
	const lam = x1 * x1 / (rx * rx) + y1 * y1 / (ry * ry);
	if (lam > 1) {
		rx *= Math.sqrt(lam);
		ry *= Math.sqrt(lam);
	}
	let sq = (rx * rx * ry * ry - rx * rx * y1 * y1 - ry * ry * x1 * x1) /
		(rx * rx * y1 * y1 + ry * ry * x1 * x1);
	sq = sq < 0 ? 0 : Math.sqrt(sq);
	if (!!large === !!sweep)
		sq = -sq;
	const cx1 = sq * rx * y1 / ry, cy1 = -sq * ry * x1 / rx;
	const cx = cp * cx1 - sp * cy1 + (x0 + x) / 2;
	const cy = sp * cx1 + cp * cy1 + (y0 + y) / 2;
	const a0 = Math.atan2((y1 - cy1) / ry, (x1 - cx1) / rx);
	const a1 = Math.atan2((-y1 - cy1) / ry, (-x1 - cx1) / rx);
	p.ellipse(cx, cy, rx, ry, phi, a0, a1, !sweep);
}

const C2D_XF = -1;	/* in a Path2D: [C2D_XF, matrix, calls] */
class Path2D {
	constructor(from) {
		this._p = [];
		if (from instanceof Path2D)
			this._p = from._p.slice();
		else if (from !== undefined)
			svgPath(this, String(from));
	}
	_op(...a) { this._p.push(a); }
	addPath(path, m) {
		if (!(path instanceof Path2D))
			throw new TypeError('not a Path2D');
		const t = m === undefined || m === null ? null : c2dInit(m);
		if (!t)
			this._p.push(...path._p);
		else if (finite(...t))
			this._p.push([C2D_XF, t, path._p.slice()]);
	}
}
Object.assign(Path2D.prototype, pathMethods);

/* p's calls to canvas el, under transform m */
function c2dReplay(el, calls, m) {
	for (const k of calls) {
		if (k[0] === C2D_XF) {
			const n = c2dMul(m, k[1]);
			api.c2d(el, C2D.TRANSFORM, ...n);
			c2dReplay(el, k[2], n);
			api.c2d(el, C2D.TRANSFORM, ...m);
		} else {
			api.c2d(el, ...k);
		}
	}
}

function c2dState() {
	return { fill: C2D_BLACK, stroke: C2D_BLACK, lineWidth: 1, cap: 0,
		join: 0, miterLimit: 10, alpha: 1, comp: 0, dashOffset: 0,
		dash: [], blur: 0, shx: 0, shy: 0, shadow: C2D_CLEAR,
		smooth: true, quality: 'low', font: '10px sans-serif',
		align: 'start', baseline: 'alphabetic', direction: 'ltr',
		m: [1, 0, 0, 1, 0, 0] };
}

/* the font values C took: one it refuses is asked again, a canvas in
 * a document without styles refuses them all */
const c2dFonts = new Set();

class CanvasRenderingContext2D {
	constructor(key, canvas) {
		if (key !== C2D_KEY)
			throw new TypeError('Illegal constructor');
		this._c = canvas;
		this._reset();
	}
	/* a new state, as the canvas' in C is after its size was set */
	_reset() {
		this._s = c2dState();
		this._saved = [];
		this._dirty = true;
		this._told = [null, null];
		this._toldV = [0, 0];
	}
	get canvas() { return this._c; }
	getContextAttributes() {
		return { alpha: true, colorSpace: 'srgb', desynchronized: false,
			willReadFrequently: false };
	}
	isContextLost() { return false; }
	_op(...a) { api.c2d(this._c, ...a); }
	/* before a call that draws: the state C does not have yet, and
	 * the paint (which: 0 the fill's, 1 the stroke's) */
	_sync(which) {
		const s = this._s, el = this._c;
		if (this._dirty) {
			const sh = s.shadow.n;
			api.c2d(el, C2D.STATE, s.lineWidth, s.cap, s.join,
				s.miterLimit, s.alpha, s.comp, s.dashOffset, s.blur,
				s.shx, s.shy, sh >>> 24, sh >>> 16 & 255, sh >>> 8 & 255,
				sh & 255, s.smooth ? 1 : 0, ...s.dash);
			this._dirty = false;
		}
		if (which === undefined)
			return;
		const p = which ? s.stroke : s.fill;
		if (this._told[which] === p && (p._v === undefined ||
		    p._v === this._toldV[which]))
			return;
		this._told[which] = p;
		if (p instanceof CanvasGradient) {
			this._toldV[which] = p._v;
			api.c2d(el, C2D.GRADIENT, which, p._kind, ...p._geom,
				...p._stops.flat());
		} else if (p instanceof CanvasPattern) {
			/* the source's pixels as they are now; nothing to
			 * draw: a paint that paints nothing */
			if (!api.c2dPattern(el, which, p._src, p._rep))
				api.c2d(el, C2D.COLOR, which, 0, 0, 0, 0);
		} else {
			api.c2d(el, C2D.COLOR, which, p.n >>> 24, p.n >>> 16 & 255,
				p.n >>> 8 & 255, p.n & 255);
		}
	}

	save() {
		const s = this._s;
		this._saved.push(Object.assign({}, s, { m: s.m.slice() }));
		api.c2d(this._c, C2D.SAVE);
	}
	restore() {
		if (!this._saved.length)
			return;
		this._s = this._saved.pop();
		this._dirty = true;
		api.c2d(this._c, C2D.RESTORE);
		api.c2d(this._c, C2D.TRANSFORM, ...this._s.m);
	}
	reset() {
		api.c2d(this._c, C2D.RESET);
		this._reset();
	}

	_setM(m) {
		if (!finite(...m))
			return;
		this._s.m = m;
		api.c2d(this._c, C2D.TRANSFORM, ...m);
	}
	scale(x, y) { this._setM(c2dMul(this._s.m, [+x, 0, 0, +y, 0, 0])); }
	rotate(a) {
		const c = Math.cos(a), s = Math.sin(a);
		this._setM(c2dMul(this._s.m, [c, s, -s, c, 0, 0]));
	}
	translate(x, y) { this._setM(c2dMul(this._s.m, [1, 0, 0, 1, +x, +y])); }
	transform(a, b, c, d, e, f) {
		this._setM(c2dMul(this._s.m, [+a, +b, +c, +d, +e, +f]));
	}
	setTransform(a, b, c, d, e, f) {
		this._setM(a === undefined ? [1, 0, 0, 1, 0, 0] :
			typeof a === 'object' && a ? c2dInit(a) :
			[+a, +b, +c, +d, +e, +f]);
	}
	resetTransform() { this._setM([1, 0, 0, 1, 0, 0]); }
	getTransform() { return new DOMMatrix(this._s.m); }

	get globalAlpha() { return this._s.alpha; }
	set globalAlpha(v) {
		v = +v;
		if (v >= 0 && v <= 1) {
			this._s.alpha = v;
			this._dirty = true;
		}
	}
	get globalCompositeOperation() { return C2D_OPS[this._s.comp]; }
	set globalCompositeOperation(v) {
		const i = C2D_OPS.indexOf(String(v));
		if (i >= 0) {
			this._s.comp = i;
			this._dirty = true;
		}
	}
	get imageSmoothingEnabled() { return this._s.smooth; }
	set imageSmoothingEnabled(v) {
		this._s.smooth = !!v;
		this._dirty = true;
	}
	get imageSmoothingQuality() { return this._s.quality; }
	set imageSmoothingQuality(v) {
		if (['low', 'medium', 'high'].includes(v))
			this._s.quality = v;
	}
	get filter() { return 'none'; }
	set filter(v) {}

	_style(v, old) {
		if (v instanceof CanvasGradient || v instanceof CanvasPattern)
			return v;
		return typeof v === 'string' && c2dColor(this._c, v) || old;
	}
	get fillStyle() { return this._s.fill.css || this._s.fill; }
	set fillStyle(v) { this._s.fill = this._style(v, this._s.fill); }
	get strokeStyle() { return this._s.stroke.css || this._s.stroke; }
	set strokeStyle(v) { this._s.stroke = this._style(v, this._s.stroke); }
	createLinearGradient(x0, y0, x1, y1) {
		const g = [+x0, +y0, +x1, +y1];
		if (!finite(...g))
			throw new TypeError('not finite');
		return new CanvasGradient(C2D_KEY, this._c, 1, g);
	}
	createRadialGradient(x0, y0, r0, x1, y1, r1) {
		const g = [+x0, +y0, +r0, +x1, +y1, +r1];
		if (!finite(...g))
			throw new TypeError('not finite');
		if (r0 < 0 || r1 < 0)
			throw new DOMException('negative radius', 'IndexSizeError');
		return new CanvasGradient(C2D_KEY, this._c, 2, g);
	}
	createConicGradient(angle, x, y) {
		const g = [+angle, +x, +y];
		if (!finite(...g))
			throw new TypeError('not finite');
		return new CanvasGradient(C2D_KEY, this._c, 3, g);
	}
	createPattern(image, repetition) {
		const rep = { '': 3, repeat: 3, 'repeat-x': 1, 'repeat-y': 2,
			'no-repeat': 0 }[repetition === null ? '' : String(repetition)];
		if (!c2dSource(image))
			throw new TypeError('not an image nor a canvas');
		if (rep === undefined)
			throw new DOMException('not a repetition', 'SyntaxError');
		if (!c2dSize(image))
			return null;
		return new CanvasPattern(C2D_KEY, image, rep);
	}

	get shadowOffsetX() { return this._s.shx; }
	set shadowOffsetX(v) {
		if (Number.isFinite(v = +v)) {
			this._s.shx = v;
			this._dirty = true;
		}
	}
	get shadowOffsetY() { return this._s.shy; }
	set shadowOffsetY(v) {
		if (Number.isFinite(v = +v)) {
			this._s.shy = v;
			this._dirty = true;
		}
	}
	get shadowBlur() { return this._s.blur; }
	set shadowBlur(v) {
		if (Number.isFinite(v = +v) && v >= 0) {
			this._s.blur = v;
			this._dirty = true;
		}
	}
	get shadowColor() { return this._s.shadow.css; }
	set shadowColor(v) {
		const c = typeof v === 'string' && c2dColor(this._c, v);
		if (c) {
			this._s.shadow = c;
			this._dirty = true;
		}
	}

	get lineWidth() { return this._s.lineWidth; }
	set lineWidth(v) {
		if (Number.isFinite(v = +v) && v > 0) {
			this._s.lineWidth = v;
			this._dirty = true;
		}
	}
	get lineCap() { return C2D_CAPS[this._s.cap]; }
	set lineCap(v) {
		const i = C2D_CAPS.indexOf(v);
		if (i >= 0) {
			this._s.cap = i;
			this._dirty = true;
		}
	}
	get lineJoin() { return C2D_JOINS[this._s.join]; }
	set lineJoin(v) {
		const i = C2D_JOINS.indexOf(v);
		if (i >= 0) {
			this._s.join = i;
			this._dirty = true;
		}
	}
	get miterLimit() { return this._s.miterLimit; }
	set miterLimit(v) {
		if (Number.isFinite(v = +v) && v > 0) {
			this._s.miterLimit = v;
			this._dirty = true;
		}
	}
	get lineDashOffset() { return this._s.dashOffset; }
	set lineDashOffset(v) {
		if (Number.isFinite(v = +v)) {
			this._s.dashOffset = v;
			this._dirty = true;
		}
	}
	setLineDash(a) {
		a = Array.from(a, Number);
		if (a.some((v) => !Number.isFinite(v) || v < 0))
			return;
		this._s.dash = a.length % 2 ? a.concat(a) : a;
		this._dirty = true;
	}
	getLineDash() { return this._s.dash.slice(); }

	get font() { return this._s.font; }
	set font(v) {
		v = String(v);
		if (!c2dFonts.has(v)) {
			if (!api.c2dText(this._c, 3, v, ''))
				return;
			if (c2dFonts.size > 200)
				c2dFonts.clear();
			c2dFonts.add(v);
		}
		this._s.font = v;
	}
	get textAlign() { return this._s.align; }
	set textAlign(v) {
		if (C2D_ALIGNS.includes(v))
			this._s.align = v;
	}
	get textBaseline() { return this._s.baseline; }
	set textBaseline(v) {
		if (C2D_BASELINES.includes(v))
			this._s.baseline = v;
	}
	get direction() { return this._s.direction; }
	set direction(v) {
		if (['ltr', 'rtl', 'inherit'].includes(v))
			this._s.direction = v;
	}
	get letterSpacing() { return '0px'; }
	set letterSpacing(v) {}
	get wordSpacing() { return '0px'; }
	set wordSpacing(v) {}
	get fontKerning() { return 'auto'; }
	set fontKerning(v) {}
	get fontStretch() { return 'normal'; }
	set fontStretch(v) {}
	get fontVariantCaps() { return 'normal'; }
	set fontVariantCaps(v) {}
	get textRendering() { return 'auto'; }
	set textRendering(v) {}

	/* fill(), fill(rule), fill(path), fill(path, rule): what runs with
	 * the given Path2D in the current path's place */
	_with(path, fn) {
		if (!(path instanceof Path2D))
			return fn();
		const el = this._c;
		api.c2d(el, C2D.SWAP_PATH);
		api.c2d(el, C2D.BEGIN);
		c2dReplay(el, path._p, this._s.m);
		const r = fn();
		api.c2d(el, C2D.SWAP_PATH);
		return r;
	}
	beginPath() { api.c2d(this._c, C2D.BEGIN); }
	fill(a, b) {
		const rule = a instanceof Path2D ? b : a;
		this._sync(0);
		this._with(a, () => api.c2d(this._c, C2D.FILL,
			rule === 'evenodd' ? 1 : 0));
	}
	stroke(path) {
		this._sync(1);
		this._with(path, () => api.c2d(this._c, C2D.STROKE));
	}
	clip(a, b) {
		const rule = a instanceof Path2D ? b : a;
		this._with(a, () => api.c2d(this._c, C2D.CLIP,
			rule === 'evenodd' ? 1 : 0));
	}
	isPointInPath(a, b, c, d) {
		const [x, y, rule] = a instanceof Path2D ? [b, c, d] : [a, b, c];
		return !!this._with(a, () => api.c2d(this._c, C2D.IN_PATH, +x, +y,
			rule === 'evenodd' ? 1 : 0));
	}
	isPointInStroke(a, b, c) {
		const [x, y] = a instanceof Path2D ? [b, c] : [a, b];
		this._sync();
		return !!this._with(a, () => api.c2d(this._c, C2D.IN_STROKE,
			+x, +y));
	}
	drawFocusIfNeeded() {}

	clearRect(x, y, w, h) {
		api.c2d(this._c, C2D.CLEAR_RECT, +x, +y, +w, +h);
	}
	fillRect(x, y, w, h) {
		this._sync(0);
		api.c2d(this._c, C2D.FILL_RECT, +x, +y, +w, +h);
	}
	strokeRect(x, y, w, h) {
		this._sync(1);
		api.c2d(this._c, C2D.STROKE_RECT, +x, +y, +w, +h);
	}

	/* textAlign for C: 0 left, 1 center, 2 right */
	_align() {
		const s = this._s, rtl = s.direction === 'rtl';
		return s.align === 'center' ? 1 : (s.align === 'right' ||
			s.align === (rtl ? 'start' : 'end')) ? 2 : 0;
	}
	_text(how, text, x, y, max) {
		const s = this._s, al = this._align();
		/* a maximum that is no width draws nothing */
		if (how < 2 && max !== undefined && !(max > 0))
			return null;
		if (how < 2)
			this._sync(how);
		return api.c2dText(this._c, how, s.font,
			String(text).replace(/[\t\n\f\r]/g, ' '), +x, +y,
			max === undefined ? 0 : +max, al,
			C2D_BASELINES.indexOf(s.baseline));
	}
	fillText(text, x, y, max) { this._text(0, text, x, y, max); }
	strokeText(text, x, y, max) { this._text(1, text, x, y, max); }
	measureText(text) {
		const m = this._text(2, text, 0, 0) || [0, 0, 0, 0, 0, 0, 0, 0];
		const t = new TextMetrics();
		/* m[5]: the alphabetic baseline under the point; m[6] and
		 * m[7]: the em box above and below that baseline */
		const s = this._s, font = s.font, base = s.baseline, el = this._c;
		const al = this._align();
		text = String(text);
		t._get = () => api.c2dText(el, 4, font, text, 0, 0, 0, al,
			C2D_BASELINES.indexOf(base)) || [0, 0, 0, 0];
		const v = { width: m[0], fontBoundingBoxAscent: m[3],
			fontBoundingBoxDescent: m[4],
			emHeightAscent: m[6] - m[5], emHeightDescent: m[7] + m[5],
			hangingBaseline: m[6] * 0.8 - m[5],
			alphabeticBaseline: -m[5],
			ideographicBaseline: -m[7] - m[5] };
		for (const [k, value] of Object.entries(v))
			Object.defineProperty(t, k, { value, enumerable: true });
		return t;
	}

	drawImage(image, ...a) {
		if (!c2dSource(image))
			throw new TypeError('not an image nor a canvas');
		a = a.map(Number);
		if (typeof HTMLVideoElement === 'function' && image instanceof HTMLVideoElement) {
			const vs = api.c2dSize(image);
			if (!vs || vs[0] <= 0 || vs[1] <= 0) return;
		}
		const size = c2dSize(image);
		if (!size)
			return;
		if (a.length < 2 || !finite(...a))
			return;
		const r = a.length >= 8 ? a.slice(0, 8) : [0, 0, size[0], size[1],
			a[0], a[1], a.length >= 4 ? a[2] : size[0],
			a.length >= 4 ? a[3] : size[1]];
		this._sync();
		api.c2dDraw(this._c, image, ...r);
	}

	createImageData(a, b) {
		if (a instanceof ImageData)
			return new ImageData(a.width, a.height);
		if (!finite(+a, +b))
			throw new TypeError('not finite');
		if (!(a | 0) || !(b | 0))
			throw new DOMException('no pixels', 'IndexSizeError');
		return new ImageData(Math.abs(a | 0), Math.abs(b | 0));
	}
	getImageData(x, y, w, h) {
		x |= 0;
		y |= 0;
		w |= 0;
		h |= 0;
		if (!w || !h)
			throw new DOMException('no pixels', 'IndexSizeError');
		if (w < 0) {
			x += w;
			w = -w;
		}
		if (h < 0) {
			y += h;
			h = -h;
		}
		const b = api.c2dGet(this._c, x, y, w, h);
		if (b === null)
			throw new DOMException('the canvas has pixels of another ' +
				'origin', 'SecurityError');
		return new ImageData(new Uint8ClampedArray(b), w, h);
	}
	putImageData(d, x, y, ...dirty) {
		if (!(d instanceof ImageData))
			throw new TypeError('not an ImageData');
		const a = [d.data.buffer, d.data.byteOffset, d.width, d.height,
			x | 0, y | 0];
		if (dirty.length >= 4)
			a.push(dirty[0] | 0, dirty[1] | 0, dirty[2] | 0, dirty[3] | 0);
		api.c2dPut(this._c, ...a);
	}
}
Object.assign(CanvasRenderingContext2D.prototype, pathMethods);
for (const k of Object.keys(pathMethods))
	Object.defineProperty(CanvasRenderingContext2D.prototype, k,
		{ enumerable: false });

/* What drawImage() and createPattern() take */
function c2dSource(el) {
	return el instanceof HTMLImageElement ||
		el instanceof HTMLCanvasElement ||
		(typeof HTMLVideoElement === 'function' && el instanceof HTMLVideoElement);
}
/* Its size when it has pixels now, else null; an image not asked for
 * yet is, for a later call */
function c2dSize(el) {
	if (el instanceof HTMLImageElement)
		el._own();
	const s = api.c2dSize(el);
	if (!s && el instanceof HTMLImageElement)
		el._load();
	return s && s[0] > 0 && s[1] > 0 ? s : null;
}

/* Bytes in base64, for toDataURL() */
function bytesB64(b) {
	let out = '', i;
	for (i = 0; i + 2 < b.length; i += 3) {
		const n = b[i] << 16 | b[i + 1] << 8 | b[i + 2];
		out += B64[n >> 18] + B64[n >> 12 & 63] + B64[n >> 6 & 63] +
			B64[n & 63];
	}
	if (i < b.length) {
		const n = b[i] << 16 | (b[i + 1] || 0) << 8;
		out += B64[n >> 18] + B64[n >> 12 & 63] +
			(i + 1 < b.length ? B64[n >> 6 & 63] : '=') + '=';
	}
	return out;
}

html('HTMLCanvasElement', ['canvas'], (B) => class extends B {
	getContext(type) {
		if (String(type) !== '2d')
			return null;
		return this._ctx || (this._ctx =
			new CanvasRenderingContext2D(C2D_KEY, this));
	}
	_size(name, dflt) {
		const v = api.getAttr(this, name);
		return v !== null && /^[\t\n\f\r ]*\+?\d/.test(v) ?
			parseInt(v, 10) : dflt;
	}
	get width() { return this._size('width', 300); }
	set width(v) {
		api.setAttr(this, 'width', String(v >>> 0));
		this._resized();
	}
	get height() { return this._size('height', 150); }
	set height(v) {
		api.setAttr(this, 'height', String(v >>> 0));
		this._resized();
	}
	/* its size set, even to what it was: a new bitmap and state */
	_resized() {
		api.c2d(this, C2D.RESET);
		if (this._ctx)
			this._ctx._reset();
	}
	_encode(type, q) {
		if (api.c2d(this, C2D.TAINTED))
			throw new DOMException('the canvas has pixels of another ' +
				'origin', 'SecurityError');
		const jpeg = /^image\/jpeg$/i.test(type);
		const b = api.c2dEncode(this, jpeg, typeof q === 'number' ? q : -1);
		return b && { type: jpeg ? 'image/jpeg' : 'image/png',
			bytes: new Uint8Array(b) };
	}
	toDataURL(type, q) {
		const f = this._encode(type, q);
		return f ? 'data:' + f.type + ';base64,' + bytesB64(f.bytes) :
			'data:,';
	}
	toBlob(cb, type, q) {
		const f = this._encode(type, q);
		addTimer(() => cb(f ? new Blob([f.bytes], { type: f.type }) :
			null), 0, [], false);
	}
});
html('HTMLTemplateElement', ['template'], (B) => class extends B {
	get content() { return api.content(this); }
});
const SLOT = html('HTMLSlotElement', ['slot'], (B) => class extends B {
	assignedNodes(o) { return assigned(this, o && o.flatten, false); }
	assignedElements(o) { return assigned(this, o && o.flatten, true); }
});
reflect(HTMLSlotElement, ['name']);
html('HTMLLabelElement', ['label'], (B) => class extends B {
	get control() {
		const f = api.getAttr(this, 'for');
		if (f !== null)
			return byIdOf(this, f);
		return this.querySelector('input, select, textarea, button');
	}
	get form() { return formOf(this); }
});
reflect(HTMLLabelElement, [['htmlFor', 'for']]);
/* The controls of a form named n (name or id): one, or the list of a
 * radio group with its value */
function formNamed(a, n) {
	const m = a.filter((e) => e.name === n || e.id === n);
	if (m.length < 2)
		return m[0] || null;
	Object.defineProperty(m, 'value', {
		get() { const c = m.find((e) => e.checked); return c ? c.value : ''; },
		set(v) { for (const e of m) if (e.value === str(v)) e.checked = true; },
	});
	return m;
}

/* form.q, form.email: a getter per named control, looked up when read
 * (set again when the form's controls are listed, and once the page is
 * parsed: no proxy on every form) */
function formNames(form, a) {
	for (const e of a)
		for (const n of [e.name, e.id])
			if (n && !(n in form))
				Object.defineProperty(form, n, {
					get() { return formNamed(form.elements, n); },
					set(v) {
						Object.defineProperty(form, n, { value: v,
							writable: true, configurable: true });
					},
					configurable: true });
}

html('HTMLFormElement', ['form'], (B) => class extends B {
	get elements() {
		const a = list(query(this, 'input, select, textarea, button, ' +
			'fieldset, output, object', 0));
		a.namedItem = (n) => formNamed(a, n);
		for (const e of a)
			for (const n of [e.name, e.id])
				if (n && !(n in a))
					Object.defineProperty(a, n, { get: () =>
						formNamed(a, n), configurable: true });
		formNames(this, a);
		return a;
	}
	get length() { return this.elements.length; }
	submit() { submitForm(this, null); }
	requestSubmit(submitter) {
		const ev = new SubmitEvent('submit', { bubbles: true,
			cancelable: true, submitter: submitter || null });
		if (dispatch(this, ev))
			submitForm(this, submitter || null);
	}
	reset() {
		if (dispatch(this, new Event('reset', { bubbles: true,
		    cancelable: true })))
			for (const e of this.elements)
				if (e.localName === 'input' &&
				    /^(checkbox|radio)$/.test(e.type))
					e.checked = e.defaultChecked;
				else if (e.localName === 'input' ||
					 e.localName === 'textarea')
					e.value = e.defaultValue;
	}
	checkValidity() { return true; }
	reportValidity() { return true; }
});
reflect(HTMLFormElement, ['action'], 'url');
reflect(HTMLFormElement, ['name', 'target', 'enctype', 'autocomplete',
	['acceptCharset', 'accept-charset']]);
reflect(HTMLFormElement, ['noValidate'], 'bool');
Object.defineProperty(HTMLFormElement.prototype, 'method', {
	get() {
		return (api.getAttr(this, 'method') || 'get').toLowerCase() ===
			'post' ? 'post' : 'get';
	},
	set(v) { api.setAttr(this, 'method', str(v)); },
});

/* form.submit(): GET as a URL, POST through the host's navigation */
function submitForm(form, submitter) {
	const data = new FormData(form, submitter);
	const q = new URLSearchParams();
	for (const [k, v] of data)
		q.append(k, v);
	let action = form.action || document.URL;
	if (form.method === 'post') {
		/* the host sends it, as for a click on its button: the form
		 * and its submitter marked for it to find */
		api.setAttr(form, 'data-soie-submit', '');
		if (submitter)
			api.setAttr(submitter, 'data-soie-submitter', '');
		api.navigate(action, 3);
		return;
	}
	action = action.replace(/[?#].*$/, '') + '?' + q;
	api.navigate(action, false);
}

const formControl = (B) => class extends B {
	get form() { return formOf(this); }
	get labels() {
		const a = this.id ? [...document.querySelectorAll('label[for="' +
			this.id.replace(/["\\]/g, '\\$&') + '"]')] : [];
		const l = this.closest('label');
		if (l && !a.includes(l))
			a.push(l);
		return list(a);
	}
	get validity() {
		return { valid: true, valueMissing: false, typeMismatch: false,
			patternMismatch: false, tooLong: false, tooShort: false,
			rangeUnderflow: false, rangeOverflow: false,
			stepMismatch: false, badInput: false, customError: false };
	}
	get validationMessage() { return ''; }
	get willValidate() { return true; }
	checkValidity() { return true; }
	reportValidity() { return true; }
	setCustomValidity() {}
};
html('HTMLInputElement', ['input'], (B) => class extends formControl(B) {
	get type() {
		const t = (api.getAttr(this, 'type') || 'text').toLowerCase();
		return /^(hidden|text|search|tel|url|email|password|date|month|week|time|datetime-local|number|range|color|checkbox|radio|file|submit|image|reset|button)$/
			.test(t) ? t : 'text';
	}
	set type(v) { api.setAttr(this, 'type', str(v)); }
	get value() {
		const v = api.getAttr(this, 'value');
		if (v === null)
			return /^(checkbox|radio)$/.test(this.type) ? 'on' : '';
		return v;
	}
	set value(v) {
		const was = this.value;
		api.setAttr(this, 'value', v === null ? '' : str(v));
		valueSet(this, was);
	}
	get defaultValue() { return api.getAttr(this, 'value') || ''; }
	set defaultValue(v) { api.setAttr(this, 'value', str(v)); }
	get checked() { return api.getAttr(this, 'checked') !== null; }
	set checked(v) {
		if (v) {
			if (this.type === 'radio' && this.name) {
				const f = this.form || document;
				for (const r of f.querySelectorAll('input[type=radio]'))
					if (r !== this && r.name === this.name)
						api.removeAttr(r, 'checked');
			}
			api.setAttr(this, 'checked', '');
		} else {
			api.removeAttr(this, 'checked');
		}
	}
	get defaultChecked() { return this.checked; }
	set defaultChecked(v) { this.checked = v; }
	get valueAsNumber() { return parseFloat(this.value); }
	set valueAsNumber(v) { this.value = String(v); }
	get files() {
		if (this._files)
			return list(this._files.slice());
		if (this.type === 'file' && api.readFile) {
			const rf = api.readFile(this);
			if (rf && rf.bytes)
				return list([new File([rf.bytes], rf.name, { type: rf.type, lastModified: rf.lastModified })]);
		}
		return list([]);
	}
	set files(v) {
		this._files = v ? [...v].filter((f) => f instanceof File) : [];
	}
	setRangeText() {}
	stepUp() {}
	stepDown() {}
	_pickFile() {
		if (this.disabled || !api.pickFile)
			return;
		if (!api.pickFile(this, this.accept || null, !!this.multiple))
			return;
		this._files = null;
		const rf = api.readFile ? api.readFile(this) : null;
		if (rf && rf.bytes)
			this._files = [new File([rf.bytes], rf.name, { type: rf.type, lastModified: rf.lastModified })];
		dispatch(this, new Event('input', { bubbles: true, composed: true }));
		dispatch(this, new Event('change', { bubbles: true }));
	}
	showPicker() {
		if (this.type === 'file')
			this._pickFile();
	}
	click() {
		if (this.disabled)
			return;
		const t = this.type;
		const was = this.checked;
		if (t === 'checkbox')
			this.checked = !was;
		else if (t === 'radio')
			this.checked = true;
		const ev = new MouseEvent('click', { bubbles: true,
			cancelable: true, composed: true, view: g, detail: 1 });
		if (!dispatch(this, ev)) {
			if (t === 'checkbox' || t === 'radio')
				this.checked = was;
			return;
		}
		if (t === 'file') {
			this._pickFile();
		} else if ((t === 'checkbox' || t === 'radio') && was !== this.checked) {
			dispatch(this, new InputEvent('input', { bubbles: true,
				composed: true }));
			dispatch(this, new Event('change', { bubbles: true }));
		} else {
			activation(this, false);
		}
	}
});
reflect(HTMLInputElement, ['name', 'placeholder', 'autocomplete',
	'accept', 'alt', 'pattern', 'min', 'max', 'step', 'dirName',
	'inputMode', 'list']);
reflect(HTMLInputElement, ['src', 'formAction'], 'url');
reflect(HTMLInputElement, ['disabled', 'required', 'readOnly', 'multiple',
	'autofocus', 'formNoValidate'], 'bool');
reflect(HTMLInputElement, ['size', 'maxLength', 'minLength'], 'int');
html('HTMLTextAreaElement', ['textarea'], (B) => class extends formControl(B) {
	get type() { return 'textarea'; }
	/* the value typed or set lives in the value attribute, as the
	 * shell and the engine keep it; the text inside is the default */
	get value() {
		const v = api.getAttr(this, 'value');
		return v === null ? this.textContent : v;
	}
	set value(v) {
		const was = this.value;
		api.setAttr(this, 'value', v === null ? '' : str(v));
		valueSet(this, was);
	}
	get defaultValue() { return this.textContent; }
	set defaultValue(v) { this.textContent = v; }
	get textLength() { return this.value.length; }
});
reflect(HTMLTextAreaElement, ['name', 'placeholder', 'autocomplete',
	'wrap', 'dirName']);
reflect(HTMLTextAreaElement, ['disabled', 'required', 'readOnly',
	'autofocus'], 'bool');
reflect(HTMLTextAreaElement, ['rows', 'cols', 'maxLength', 'minLength'],
	'int');

/* The selection of text fields: the host keeps the focused one's (byte
 * offsets in the value, api.fieldSel()), an unfocused one keeps what a
 * script set here */
const fieldSels = new WeakMap();
function utf8Len(s, i) {
	let n = 0;
	for (let k = 0; k < i && k < s.length; k++) {
		const c = s.charCodeAt(k);
		if (c < 0x80) n += 1;
		else if (c < 0x800) n += 2;
		else if (c >= 0xd800 && c < 0xdc00 && k + 1 < s.length) {
			n += 4;
			k++;
		} else n += 3;
	}
	return n;
}
function u16Index(s, b) {
	let k = 0;
	if (b < 0)
		return s.length;
	for (;;) {
		const c = s.charCodeAt(k), step = c >= 0xd800 && c < 0xdc00 ?
			2 : 1;
		if (k >= s.length || utf8Len(s, k + step) > b)
			return Math.min(k, s.length);
		k += step;
	}
}
/* a script changed the value: the caret goes to its end */
function valueSet(el, was) {
	if (el.value === was)
		return;
	fieldSels.delete(el);
	api.setFieldSel(el, -1, -1);
}
function selectable(el) {
	return el.localName === 'textarea' ||
		/^(text|search|url|tel|password)$/.test(el.type);
}
function fieldSel(el) {
	const v = el.value, r = api.fieldSel(el);
	if (r) {
		const a = u16Index(v, r[0]), c = u16Index(v, r[1]);
		return [Math.min(a, c), Math.max(a, c), c < a ? 'backward' :
			'forward'];
	}
	const s = fieldSels.get(el) || [v.length, v.length, 'none'];
	return [Math.min(s[0], v.length), Math.min(s[1], v.length), s[2]];
}
for (const C of [HTMLInputElement, HTMLTextAreaElement])
	Object.defineProperties(C.prototype, {
		selectionStart: { configurable: true,
			get() { return selectable(this) ? fieldSel(this)[0] : null; },
			set(v) {
				const e = fieldSel(this)[1];
				this.setSelectionRange(v, Math.max(v, e));
			} },
		selectionEnd: { configurable: true,
			get() { return selectable(this) ? fieldSel(this)[1] : null; },
			set(v) { this.setSelectionRange(fieldSel(this)[0], v); } },
		selectionDirection: { configurable: true,
			get() { return selectable(this) ? fieldSel(this)[2] : null; },
			set(d) {
				const s = fieldSel(this);
				this.setSelectionRange(s[0], s[1], d);
			} },
		setSelectionRange: { configurable: true, writable: true,
			value(start, end, dir) {
				if (!selectable(this))
					return;
				const v = this.value;
				end = Math.min(Math.max(+end || 0, 0), v.length);
				start = Math.min(Math.max(+start || 0, 0), end);
				dir = dir === 'backward' || dir === 'forward' ?
					dir : 'none';
				fieldSels.set(this, [start, end, dir]);
				const a = utf8Len(v, start), z = utf8Len(v, end);
				if (dir === 'backward')
					api.setFieldSel(this, z, a);
				else
					api.setFieldSel(this, a, z);
			} },
		select: { configurable: true, writable: true,
			value() { this.setSelectionRange(0, this.value.length); } },
	});
html('HTMLButtonElement', ['button'], (B) => class extends formControl(B) {
	get type() {
		const t = (api.getAttr(this, 'type') || '').toLowerCase();
		return t === 'button' || t === 'reset' ? t : 'submit';
	}
	set type(v) { api.setAttr(this, 'type', str(v)); }
});
reflect(HTMLButtonElement, ['name', 'value']);
reflect(HTMLButtonElement, ['formAction'], 'url');
reflect(HTMLButtonElement, ['disabled', 'autofocus', 'formNoValidate'],
	'bool');
for (const C of [HTMLButtonElement, HTMLInputElement]) {
	Object.defineProperties(C.prototype, {
		popoverTargetElement: {
			get() {
				if (this._popoverTarget !== undefined)
					return this._popoverTarget;
				const id = api.getAttr(this, 'popovertarget');
				if (!id)
					return null;
				const root = this.getRootNode ? this.getRootNode() : document;
				return root && root.getElementById ? root.getElementById(id) :
					(document ? document.getElementById(id) : null);
			},
			set(v) {
				if (v === null) {
					this._popoverTarget = null;
					api.removeAttr(this, 'popovertarget');
				} else if (v instanceof Element) {
					this._popoverTarget = v;
				}
			},
			configurable: true,
		},
		popoverTargetAction: {
			get() {
				const v = (api.getAttr(this, 'popovertargetaction') || '').toLowerCase();
				return v === 'show' || v === 'hide' ? v : 'toggle';
			},
			set(v) { api.setAttr(this, 'popovertargetaction', String(v)); },
			configurable: true,
		},
	});
}
html('HTMLSelectElement', ['select'], (B) => class extends formControl(B) {
	get options() {
		const a = list(query(this, 'option', 0));
		a.selectedIndex = this.selectedIndex;
		a.add = (o, before) => this.add(o, before);
		a.remove = (i) => this.remove(i);
		return a;
	}
	get length() { return this.options.length; }
	get type() { return this.multiple ? 'select-multiple' : 'select-one'; }
	get selectedOptions() {
		return list(this.options.filter((o) => o.selected));
	}
	get selectedIndex() {
		const o = query(this, 'option', 0);
		const i = o.findIndex((x) => x.hasAttribute('selected'));
		return i >= 0 ? i : o.length && !this.multiple ? 0 : -1;
	}
	set selectedIndex(i) {
		this.options.forEach((o, k) => {
			if (k === i)
				api.setAttr(o, 'selected', '');
			else if (!this.multiple)
				api.removeAttr(o, 'selected');
		});
	}
	get value() {
		const o = this.options[this.selectedIndex];
		return o ? o.value : '';
	}
	set value(v) {
		this.selectedIndex = this.options.findIndex((o) =>
			o.value === String(v));
	}
	item(i) { return this.options[i] || null; }
	namedItem(n) {
		return this.options.find((o) => o.id === n || o.name === n) ||
			null;
	}
	add(o, before) {
		const ref = typeof before === 'number' ? this.options[before] :
			before;
		this.insertBefore(o, ref || null);
	}
	remove(i) {
		if (i === undefined)
			return childNode.remove.call(this);
		const o = this.options[i];
		if (o)
			o.remove();
	}
});
reflect(HTMLSelectElement, ['name', 'autocomplete']);
reflect(HTMLSelectElement, ['disabled', 'required', 'multiple',
	'autofocus'], 'bool');
reflect(HTMLSelectElement, ['size'], 'int');
html('HTMLOptionElement', ['option'], (B) => class extends B {
	get value() {
		const v = api.getAttr(this, 'value');
		return v === null ? this.text : v;
	}
	set value(v) { api.setAttr(this, 'value', str(v)); }
	get text() { return textOf(this).replace(/\s+/g, ' ').trim(); }
	set text(v) { this.textContent = v; }
	get label() { return api.getAttr(this, 'label') || this.text; }
	get selected() {
		const s = this.closest('select');
		if (!s)
			return this.hasAttribute('selected');
		return s.options[s.selectedIndex] === this ||
			(s.multiple && this.hasAttribute('selected'));
	}
	set selected(v) {
		const s = this.closest('select');
		if (v && s && !s.multiple)
			for (const o of s.options)
				api.removeAttr(o, 'selected');
		if (v)
			api.setAttr(this, 'selected', '');
		else
			api.removeAttr(this, 'selected');
	}
	get defaultSelected() { return this.hasAttribute('selected'); }
	get index() {
		const s = this.closest('select');
		return s ? s.options.indexOf(this) : 0;
	}
	get form() { return formOf(this); }
});
reflect(HTMLOptionElement, ['disabled'], 'bool');
html('HTMLOptGroupElement', ['optgroup']);
reflect(HTMLOptGroupElement, ['label']);
reflect(HTMLOptGroupElement, ['disabled'], 'bool');
html('HTMLFieldSetElement', ['fieldset'], (B) => class extends formControl(B) {
	get elements() {
		return list(query(this, 'input, select, textarea, button', 0));
	}
});
reflect(HTMLFieldSetElement, ['name']);
reflect(HTMLFieldSetElement, ['disabled'], 'bool');
html('HTMLLegendElement', ['legend']);
html('HTMLOutputElement', ['output'], (B) => class extends formControl(B) {
	get value() { return this.textContent; }
	set value(v) { this.textContent = v; }
});
html('HTMLProgressElement', ['progress']);
html('HTMLMeterElement', ['meter']);
for (const C of [HTMLProgressElement, HTMLMeterElement])
	for (const k of ['value', 'max', 'min', 'low', 'high', 'optimum'])
		Object.defineProperty(C.prototype, k, {
			get() { return parseFloat(api.getAttr(this, k)) || 0; },
			set(v) { api.setAttr(this, k, String(+v)); },
		});
html('HTMLDetailsElement', ['details']);
reflect(HTMLDetailsElement, ['open'], 'bool');
html('HTMLDialogElement', ['dialog'], (B) => class extends B {
	show() { api.setAttr(this, 'open', ''); }
	showModal() { api.setAttr(this, 'open', ''); }
	close(v) {
		if (v !== undefined)
			this.returnValue = v;
		api.removeAttr(this, 'open');
		dispatch(this, new Event('close'));
	}
});
reflect(HTMLDialogElement, ['open'], 'bool');
/* Media: the engine's players (SOIE_MEDIA_* operations) */
const M_PLAY = 0, M_PAUSE = 1, M_SEEK = 3, M_VOLUME = 4, M_MUTE = 5,
	M_CLOSE = 6, M_RATE = 7, M_LOAD = 8;
class TimeRanges {
	constructor(a = []) { this._a = a; }
	get length() { return this._a.length >> 1; }
	start(i) { return this._at(i, 0); }
	end(i) { return this._at(i, 1); }
	_at(i, k) {
		i = i >>> 0;
		if (i >= this.length)
			throw new DOMException('no range ' + i, 'IndexSizeError');
		return this._a[2 * i + k];
	}
}
html('HTMLMediaElement', [], (B) => class extends B {
	get _st() { return api.playerState(this); }
	get srcObject() { return this._srcObject || null; }
	set srcObject(v) {
		this._srcObject = v || null;
		mediaLoad(this);
	}
	get seeking() {
		const s = this._st;
		return this._seekMark !== undefined && !!s &&
			s.seeks === this._seekMark;
	}
	get paused() {
		const s = this._st;
		return s ? s.paused : !this._wantPlay;
	}
	get ended() {
		const s = this._st;
		return !!(s && s.ended);
	}
	get currentTime() {
		const s = this._st;
		return s ? s.time : this._seekTo || 0;
	}
	set currentTime(v) {
		this._seekTo = +v || 0;
		const s = api.playerState(this);
		if (s) {
			/* the player says when it is done: seeked */
			this._seekMark = s.seeks;
			api.player(this, M_SEEK, this._seekTo);
			this._seekTo = 0;
		}
		addTimer(() => {
			dispatch(this, new Event('seeking'));
			if (!s)
				dispatch(this, new Event('seeked'));
		}, 0, [], false);
	}
	get duration() {
		const s = this._st;
		if (this._ms) {
			const md = this._ms.duration;
			if (!isNaN(md) && md > 0) return md;
		}
		if (s && s.duration > 0) return s.duration;
		return this._meta && this._meta.duration > 0 ? this._meta.duration : NaN;
	}
	get readyState() {
		const s = this._st;
		if (this._ms) {
			/* what is buffered at the position */
			if (!s || !(s.duration > 0))
				return 0;
			const r = api.mseBuffered(this, -1), t = s.time;
			for (let i = 0; i < r.length; i += 2)
				if (t >= r[i] && t < r[i + 1])
					return r[i + 1] - t > 0.5 ||
						this._ms.readyState === 'ended' ? 4 : 2;
			return 1;
		}
		if (s && (s.duration > 0 || s.width || s.time > 0 || (!s.paused && !s.waiting))) return 4;
		return this._meta ? 4 : 0;
	}
	get networkState() {
		const s = this._st;
		if (s)
			return (s.waiting && !s.duration && !s.width && !s.time) ? 2 : 1;
		return this._meta ? 1 : 0;
	}
	get videoWidth() {
		const s = this._st;
		return (s && s.width) ? s.width : (this._meta ? this._meta.width : 0);
	}
	get videoHeight() {
		const s = this._st;
		return (s && s.height) ? s.height : (this._meta ? this._meta.height : 0);
	}
	get volume() { return this._volume === undefined ? 1 : this._volume; }
	set volume(v) {
		this._volume = Math.min(1, Math.max(0, +v));
		api.player(this, M_VOLUME, this._volume);
		dispatch(this, new Event('volumechange'));
	}
	get defaultMuted() { return this.hasAttribute('muted'); }
	set defaultMuted(v) { this.toggleAttribute('muted', !!v); }
	get muted() { return this._muted !== undefined ? this._muted : this.hasAttribute('muted'); }
	set muted(v) {
		this._muted = !!v;
		this.toggleAttribute('muted', !!v);
		api.player(this, M_MUTE, this._muted ? 1 : 0);
		dispatch(this, new Event('volumechange'));
	}
	get playbackRate() { return this._playbackRate === undefined ? 1 : this._playbackRate; }
	set playbackRate(v) {
		const r = Number(v);
		if (!Number.isFinite(r) || r <= 0) return;
		const clamped = Math.min(16, Math.max(0.0625, r));
		const prev = this.playbackRate;
		this._playbackRate = clamped;
		api.player(this, M_RATE, clamped);
		if (clamped !== prev)
			dispatch(this, new Event('ratechange'));
	}
	get defaultPlaybackRate() { return this._defaultPlaybackRate === undefined ? 1 : this._defaultPlaybackRate; }
	set defaultPlaybackRate(v) {
		const r = Number(v);
		if (!Number.isFinite(r) || r <= 0) return;
		this._defaultPlaybackRate = Math.min(16, Math.max(0.0625, r));
	}
	get error() {
		if (this._mseError)
			return { code: this._mseError, message: 'cannot play' };
		const s = this._st;
		return s && s.error ? { code: 4, message: 'cannot play' } : null;
	}
	get buffered() {
		if (this._ms)
			return new TimeRanges(api.mseBuffered(this, -1));
		const d = this.duration;
		return new TimeRanges(isNaN(d) ? [] : [0, d]);
	}
	get seekable() {
		const ms = this._ms;
		if (ms && ms._live)
			return new TimeRanges(ms._live.slice());
		if (ms && ms.duration === Infinity) {
			const b = this.buffered;
			return new TimeRanges(b.length ? [0, b.end(b.length - 1)] : []);
		}
		return this._ms ? new TimeRanges(isNaN(this.duration) ? [] :
			[0, this.duration]) : this.buffered;
	}
	get played() {
		const t = this.currentTime;
		return new TimeRanges(t > 0 ? [0, t] : []);
	}
	get textTracks() {
		return this._textTracks || (this._textTracks = new TextTrackList());
	}
	get audioTracks() {
		return this._audioTracks || (this._audioTracks = new TextTrackList());
	}
	get videoTracks() {
		return this._videoTracks || (this._videoTracks = new TextTrackList());
	}
	addTextTrack(kind, label = '', language = '') {
		const t = new TextTrack(kind, label, language);
		this.textTracks._add(t);
		return t;
	}
	get currentSrc() { return _mediaSrc(this) || ''; }
	canPlayType(t) {
		const s = String(t || '');
		if (!api.canPlay(s)) return '';
		return /codecs=|mpeg|mp3|ogg|opus|mp4|webm|aac|wav|flac/i.test(s) ? 'probably' : 'maybe';
	}
	load() { mediaLoad(this, true); }
	play() {
		this._wantPlay = true;
		this._userPaused = false;
		if (api.player(this, M_PLAY, 0)) {
			if (this._playbackRate && this._playbackRate !== 1)
				api.player(this, M_RATE, this._playbackRate);
		} else {
			const el = this;
			const tryStart = (left) => {
				const cur = api.playerState(el);
				if (!el._wantPlay || (cur && !cur.paused)) return;
				if (api.player(el, M_PLAY, 0)) {
					api.player(el, M_MUTE, el.muted ? 1 : 0);
					if (el._volume !== undefined)
						api.player(el, M_VOLUME, el._volume);
					if (el._seekTo)
						api.player(el, M_SEEK, el._seekTo);
					el._seekTo = 0;
					dispatch(el, new Event('playing'));
					return;
				}
				if (left > 0)
					addTimer(() => tryStart(left - 1), 150, [], false);
			};
			addTimer(() => tryStart(100), 40, [], false);
			dispatch(this, new Event('play'));
			return Promise.resolve();
		}
		api.player(this, M_MUTE, this.muted ? 1 : 0);
		if (this._volume !== undefined)
			api.player(this, M_VOLUME, this._volume);
		if (this._seekTo)
			api.player(this, M_SEEK, this._seekTo);
		this._seekTo = 0;
		dispatch(this, new Event('play'));
		return Promise.resolve();
	}
	pause() {
		this._wantPlay = false;
		this._userPaused = true;
		api.player(this, M_PAUSE, 0);
	}
	fastSeek(t) { this.currentTime = t; }
});
reflect(HTMLMediaElement, ['src'], 'url');
{
	const d = Object.getOwnPropertyDescriptor(HTMLMediaElement.prototype,
		'src');
	Object.defineProperty(HTMLMediaElement.prototype, 'src', {
		get: d.get,
		set(v) {
			d.set.call(this, v);
			mediaLoad(this);
		},
		configurable: true,
	});
}
reflect(HTMLMediaElement, ['preload', 'crossOrigin']);
reflect(HTMLMediaElement, ['autoplay', 'loop', 'controls',
	['defaultMuted', 'muted']], 'bool');
for (const [k, v] of [
	['NETWORK_EMPTY', 0], ['NETWORK_IDLE', 1],
	['NETWORK_LOADING', 2], ['NETWORK_NO_SOURCE', 3],
	['HAVE_NOTHING', 0], ['HAVE_METADATA', 1],
	['HAVE_CURRENT_DATA', 2], ['HAVE_FUTURE_DATA', 3],
	['HAVE_ENOUGH_DATA', 4],
]) {
	HTMLMediaElement[k] = v;
	HTMLMediaElement.prototype[k] = v;
}
html('HTMLVideoElement', ['video'], (B) => class extends B {
	getVideoPlaybackQuality() {
		const s = this._st;
		return { creationTime: performance.now(),
			totalVideoFrames: s ? s.decoded : 0,
			droppedVideoFrames: s ? s.dropped : 0,
			corruptedVideoFrames: 0 };
	}
}, HTMLMediaElement);
reflect(HTMLVideoElement, ['poster'], 'url');
reflect(HTMLVideoElement, ['width', 'height'], 'int');
reflect(HTMLVideoElement, ['playsInline'], 'bool');
html('HTMLAudioElement', ['audio'], null, HTMLMediaElement);

/*
 * Media Source Extensions: a MediaSource attached to an element feeds
 * the element's player (api.mse*), each SourceBuffer appends to one of
 * its buffers. Appends are parsed at once: the events follow in a task.
 */
const S_REMOVE = 0, S_ABORT = 1, S_DROP = 2, S_DURATION = 3, S_END = 4;
function handlers(proto, events) {
	for (const ev of events)
		Object.defineProperty(proto, 'on' + ev, {
			get() { return (this[HANDLERS] && this[HANDLERS][ev]) || null; },
			set(v) {
				(this[HANDLERS] || (this[HANDLERS] = Object.create(null)))[ev] =
					typeof v === 'function' ? v : null;
			},
			configurable: true,
		});
}
function invalid(what) { return new DOMException(what, 'InvalidStateError'); }

/* The element's source: srcObject, else a src from createObjectURL();
 * a new one closes the player of the old one */
function _probeMediaMeta(u8, type, isVideo) {
	const meta = { duration: 1, width: isVideo ? 640 : 0, height: isVideo ? 360 : 0 };
	if (!u8 || u8.length < 16) return meta;
	const u32 = (o) => ((u8[o] << 24) | (u8[o + 1] << 16) | (u8[o + 2] << 8) | u8[o + 3]) >>> 0;
	const tag4 = (o) => String.fromCharCode(u8[o], u8[o + 1], u8[o + 2], u8[o + 3]);
	const walkIso = (start, end, depth) => {
		if (depth > 4) return;
		for (let p = start; p + 8 <= end; ) {
			let sz = u32(p), hdr = 8;
			const tp = tag4(p + 4);
			if (sz === 1 && p + 16 <= end) {
				sz = u32(p + 8) * 4294967296 + u32(p + 12);
				hdr = 16;
			} else if (sz === 0) {
				sz = end - p;
			}
			if (sz < hdr || p + sz > end) break;
			const body = p + hdr, next = p + sz;
			if (tp === 'moov' || tp === 'trak') {
				walkIso(body, next, depth + 1);
			} else if (tp === 'mvhd' && body + 20 <= next) {
				const ver = u8[body];
				if (ver === 0 && body + 20 <= next) {
					const ts = u32(body + 12), dur = u32(body + 16);
					if (ts > 0 && dur > 0) meta.duration = dur / ts;
				} else if (ver === 1 && body + 32 <= next) {
					const ts = u32(body + 20), dur = u32(body + 24) * 4294967296 + u32(body + 28);
					if (ts > 0 && dur > 0) meta.duration = dur / ts;
				}
			} else if (tp === 'tkhd' && isVideo) {
				const ver = u8[body];
				const wo = ver === 1 ? body + 88 : body + 76;
				if (wo + 8 <= next) {
					const w = u32(wo) >>> 16, h = u32(wo + 4) >>> 16;
					if (w > 0 && h > 0) { meta.width = w; meta.height = h; }
				}
			}
			p = next;
		}
	};
	if (tag4(4) === 'ftyp' || (type && /mp4|quicktime|m4v|m4a/i.test(type)))
		walkIso(0, u8.length, 0);
	return meta;
}
function _mediaSrc(el) {
	const s = el.getAttribute('src');
	if (s) return /^(blob|data):/i.test(s) ? s : (api.resolve(document.baseURI, s) || s);
	for (const c of api.children(el, true)) {
		if (api.name(c) === 'source') {
			const cs = c.getAttribute('src');
			if (cs) return /^(blob|data):/i.test(cs) ? cs : (api.resolve(document.baseURI, cs) || cs);
		}
	}
	return '';
}
function mediaLoad(el, reload) {
	const src = _mediaSrc(el);
	const ms = el._srcObject instanceof MediaSource ? el._srcObject :
		!el._srcObject && src ? objectURLs.get(src) : null;
	if (el._ms && (el._ms !== ms || reload))
		el._ms._detach();
	else if (!el._ms && (src !== el._loaded || reload) &&
		 api.playerState(el)) {
		api.player(el, M_CLOSE, 0);
		addTimer(() => dispatch(el, new Event('emptied')), 0, [], false);
	}
	el._loaded = src;
	el._seekMark = undefined;
	el._meta = null;
	el._userPaused = false;
	const mgen = el._mgen = (el._mgen || 0) + 1;
	if (ms instanceof MediaSource && !el._ms) {
		ms._attach(el);
		if (el._wantPlay)
			addTimer(() => { if (el._wantPlay) el.play().catch(() => {}); }, 30, [], false);
		return;
	}
	if (src && /^(blob|data):/i.test(src)) {
		const d = localURL(src);
		if (d && d.body && d.body.length) {
			const isVid = el.localName === 'video';
			const meta = _probeMediaMeta(d.body, d.type, isVid);
			addTimer(() => {
				if (el._mgen !== mgen) return;
				if (api.playerState(el)) return;
				el._meta = meta;
				dispatch(el, new Event('loadstart'));
				dispatch(el, new Event('durationchange'));
				dispatch(el, new Event('loadedmetadata'));
				dispatch(el, new Event('loadeddata'));
				dispatch(el, new Event('canplay'));
				dispatch(el, new Event('canplaythrough'));
				if ((el._wantPlay || ((el.isConnected || api.name(el) === 'audio') && el.hasAttribute('autoplay'))))
					el.play().catch(() => {});
			}, 10, [], false);
		} else if ((el.hasAttribute('autoplay') || el._wantPlay)) {
			addTimer(() => {
				if (el._mgen !== mgen) return;
				if ((el._wantPlay || ((el.isConnected || api.name(el) === 'audio') && el.hasAttribute('autoplay'))) && !api.playerState(el))
					el.play().catch(() => {});
			}, 20, [], false);
		}
	} else if (src) {
		const swReg = !api.worker && typeof _swContainer !== 'undefined' &&
			_swContainer && _swContainer._controller && _swContainer._controller._reg;
		let isSwSrc = false;
		if (swReg && swReg.scope) {
			isSwSrc = src.startsWith(swReg.scope);
			if (!isSwSrc) {
				try {
					isSwSrc = new URL(src).origin === new URL(swReg.scope).origin;
				} catch (_) {}
			}
		}
		const shouldAuto = el._wantPlay ||
			((el.isConnected || api.name(el) === 'audio') && el.hasAttribute('autoplay'));
		if (shouldAuto) {
			addTimer(() => {
				if (el._mgen !== mgen) return;
				if ((el._wantPlay || ((el.isConnected || api.name(el) === 'audio') && el.hasAttribute('autoplay'))) && !api.playerState(el))
					el.play().catch(() => {});
				else if ((isSwSrc || reload) && !api.playerState(el)) {
					dispatch(el, new Event('loadstart'));
					api.player(el, M_LOAD, 0);
				}
			}, el._wantPlay ? 0 : 10, [], false);
		} else if (isSwSrc || reload) {
			/* ServiceWorker-streamed media (e.g., Telegram /k/stream/...) and
			 * explicit .load() calls must open the paused player so FFmpeg probes
			 * metadata/first frame and fires loadedmetadata + canplay. */
			addTimer(() => {
				if (el._mgen !== mgen) return;
				if (!api.playerState(el)) {
					dispatch(el, new Event('loadstart'));
					api.player(el, M_LOAD, 0);
				}
			}, 0, [], false);
		}
	}
}

class TextTrackCueList {
	constructor() { this._l = []; }
	get length() { return this._l.length; }
	getCueById(id) {
		const s = String(id);
		return this._l.find((c) => c && c.id === s) || null;
	}
	_sync() {
		for (let i = 0; i < this._l.length; i++) this[i] = this._l[i];
	}
	_add(c) {
		this._l.push(c);
		this._sync();
	}
	_remove(c) {
		const i = this._l.indexOf(c);
		if (i >= 0) {
			this._l.splice(i, 1);
			delete this[this._l.length];
			this._sync();
		}
	}
	[Symbol.iterator]() { return this._l[Symbol.iterator](); }
}

class TextTrack extends EventTarget {
	constructor(kind, label = '', language = '') {
		super();
		this.kind = String(kind || 'subtitles');
		this.label = String(label || '');
		this.language = String(language || '');
		this.id = '';
		this.inBandMetadataTrackDispatchType = '';
		this.mode = 'hidden';
		this.cues = new TextTrackCueList();
		this.activeCues = new TextTrackCueList();
	}
	addCue(cue) { this.cues._add(cue); }
	removeCue(cue) { this.cues._remove(cue); this.activeCues._remove(cue); }
}

class TextTrackList extends EventTarget {
	constructor() {
		super();
		this._l = [];
	}
	get length() { return this._l.length; }
	getTrackById(id) {
		const s = String(id);
		return this._l.find((t) => t && t.id === s) || null;
	}
	_add(track) {
		this[this._l.length] = track;
		this._l.push(track);
		const ev = new Event('addtrack');
		ev.track = track;
		dispatch(this, ev);
	}
	[Symbol.iterator]() { return this._l[Symbol.iterator](); }
}

class SourceBufferList extends EventTarget {
	constructor() {
		super();
		this._l = [];
	}
	get length() { return this._l.length; }
	_set(l) {
		for (let i = 0; i < Math.max(l.length, this._l.length); i++)
			if (i < l.length)
				this[i] = l[i];
			else
				delete this[i];
		this._l = l;
	}
	[Symbol.iterator]() { return this._l[Symbol.iterator](); }
}
handlers(SourceBufferList.prototype, ['addsourcebuffer',
	'removesourcebuffer']);

class SourceBuffer extends EventTarget {
	constructor(ms, id, type) {
		super();
		this._ms = ms;
		this._id = id;
		this._type = type;
		this._offset = 0;
		this._ws = 0;
		this._we = Infinity;
		this._timer = 0;
		this.updating = false;
		this.mode = 'segments';
		this.audioTracks = list([]);
		this.videoTracks = list([]);
		this.textTracks = list([]);
	}
	_check() {
		if (!this._ms)
			throw invalid('removed from its MediaSource');
		if (this.updating)
			throw invalid('updating');
	}
	get timestampOffset() { return this._offset; }
	set timestampOffset(v) {
		this._check();
		this._offset = +v || 0;
	}
	get appendWindowStart() { return this._ws; }
	set appendWindowStart(v) {
		this._check();
		if (!(+v >= 0) || +v >= this._we)
			throw new TypeError('bad appendWindowStart');
		this._ws = +v;
	}
	get appendWindowEnd() { return this._we; }
	set appendWindowEnd(v) {
		this._check();
		if (isNaN(+v) || +v <= this._ws)
			throw new TypeError('bad appendWindowEnd');
		this._we = +v;
	}
	get buffered() {
		if (!this._ms)
			throw invalid('removed from its MediaSource');
		return new TimeRanges(this._ms._el ?
			api.mseBuffered(this._ms._el, this._id) : []);
	}
	_done(error) {
		this._timer = addTimer(() => {
			this._timer = 0;
			dispatch(this, new Event('updatestart'));
			this.updating = false;
			dispatch(this, new Event(error ? 'error' : 'update'));
			dispatch(this, new Event('updateend'));
			if (error && this._ms)
				this._ms.endOfStream('decode');
		}, 0, [], false);
	}
	appendBuffer(data) {
		const b = asBytes(data);
		if (!b)
			throw new TypeError('appendBuffer: not an ArrayBuffer');
		this._check();
		const ms = this._ms;
		if (ms._state === 'ended') {
			ms._state = 'open';
			api.mseControl(ms._el, S_END, -1, 0, 0);
			addTimer(() => dispatch(ms, new Event('sourceopen')), 0, [],
				false);
		}
		const r = api.mseAppend(ms._el, this._id, b, this._offset,
			this._ws, this._we);
		if (r === -2)
			throw new DOMException('the buffer is full',
				'QuotaExceededError');
		this.updating = true;
		this._done(r === -1);
		const el = ms._el;
		addTimer(() => dispatch(el, new Event('progress')), 0, [], false);
	}
	remove(start, end) {
		this._check();
		const ms = this._ms;
		if (isNaN(ms.duration) || !(+start >= 0) || +start > ms.duration ||
		    !(+end > +start))
			throw new TypeError('bad range');
		if (ms._state === 'ended')
			ms._state = 'open';
		api.mseControl(ms._el, S_REMOVE, this._id, +start,
			Math.min(+end, 1e300));
		this.updating = true;
		this._done(false);
	}
	abort() {
		if (!this._ms || this._ms._state !== 'open')
			throw invalid('not open');
		if (this.updating) {
			timers.delete(this._timer);
			this._timer = 0;
			this.updating = false;
			dispatch(this, new Event('abort'));
			dispatch(this, new Event('updateend'));
		}
		api.mseControl(this._ms._el, S_ABORT, this._id, 0, 0);
		this._ws = 0;
		this._we = Infinity;
	}
	changeType(type) {
		this._check();
		if (!MediaSource.isTypeSupported(type))
			throw new DOMException(type, 'NotSupportedError');
		this._type = String(type);
	}
}
handlers(SourceBuffer.prototype, ['updatestart', 'update', 'updateend',
	'error', 'abort']);

class MediaSource extends EventTarget {
	constructor() {
		super();
		this._state = 'closed';
		this._duration = NaN;
		this._el = null;
		this._live = null;
		this.sourceBuffers = new SourceBufferList();
		this.activeSourceBuffers = new SourceBufferList();
	}
	static isTypeSupported(type) { return api.mseSupported(String(type)); }
	get readyState() { return this._state; }
	get handle() { return this; }
	get duration() { return this._state === 'closed' ? NaN : this._duration; }
	set duration(v) {
		v = +v;
		if (isNaN(v) || v < 0)
			throw new TypeError('bad duration');
		if (this._state !== 'open' ||
		    this.sourceBuffers._l.some((b) => b.updating))
			throw invalid('cannot set the duration now');
		this._setDuration(v);
	}
	_setDuration(v) {
		if (v === this._duration)
			return;
		this._duration = v;
		api.mseControl(this._el, S_DURATION, -1, isFinite(v) ? v : 0, 0);
	}
	addSourceBuffer(type) {
		type = String(type);
		if (!type)
			throw new TypeError('no type');
		if (!MediaSource.isTypeSupported(type))
			throw new DOMException(type, 'NotSupportedError');
		if (this._state !== 'open')
			throw invalid('not open');
		const id = api.mseAdd(this._el, type);
		if (id < 0)
			throw new DOMException('too many SourceBuffers',
				'QuotaExceededError');
		const sb = new SourceBuffer(this, id, type);
		this.sourceBuffers._set([...this.sourceBuffers._l, sb]);
		this.activeSourceBuffers._set([...this.activeSourceBuffers._l, sb]);
		addTimer(() => {
			dispatch(this.sourceBuffers, new Event('addsourcebuffer'));
			dispatch(this.activeSourceBuffers, new Event('addsourcebuffer'));
		}, 0, [], false);
		return sb;
	}
	removeSourceBuffer(sb) {
		if (!this.sourceBuffers._l.includes(sb))
			throw new DOMException('not a SourceBuffer of this source',
				'NotFoundError');
		if (sb.updating) {
			timers.delete(sb._timer);
			sb.updating = false;
			dispatch(sb, new Event('abort'));
			dispatch(sb, new Event('updateend'));
		}
		if (this._el)
			api.mseControl(this._el, S_DROP, sb._id, 0, 0);
		sb._ms = null;
		this.sourceBuffers._set(this.sourceBuffers._l.filter((b) => b !== sb));
		this.activeSourceBuffers._set(this.activeSourceBuffers._l.filter(
			(b) => b !== sb));
		addTimer(() => {
			dispatch(this.sourceBuffers, new Event('removesourcebuffer'));
		}, 0, [], false);
	}
	endOfStream(error) {
		if (this._state !== 'open' ||
		    this.sourceBuffers._l.some((b) => b.updating))
			throw invalid('cannot end now');
		this._state = 'ended';
		addTimer(() => dispatch(this, new Event('sourceended')), 0, [],
			false);
		if (error) {
			const el = this._el;
			if (el) {
				el._mseError = error === 'network' ? 2 : 3;
				addTimer(() => dispatch(el, new Event('error')), 0, [],
					false);
			}
			return;
		}
		/* the duration: the end of what is buffered */
		let end = 0;
		for (const b of this.sourceBuffers._l) {
			const r = b.buffered;
			if (r.length)
				end = Math.max(end, r.end(r.length - 1));
		}
		if (end && (isNaN(this._duration) || end !== this._duration))
			this._setDuration(end);
		api.mseControl(this._el, S_END, -1, 1, 0);
	}
	setLiveSeekableRange(start, end) {
		if (this._state !== 'open')
			throw invalid('not open');
		if (!(+start >= 0) || +start > +end)
			throw new TypeError('bad range');
		this._live = [+start, +end];
	}
	clearLiveSeekableRange() {
		if (this._state !== 'open')
			throw invalid('not open');
		this._live = null;
	}
	_attach(el) {
		if (this._state !== 'closed' || !api.mseOpen(el)) {
			el._mseError = 4;
			addTimer(() => dispatch(el, new Event('error')), 0, [], false);
			return;
		}
		this._el = el;
		el._ms = this;
		el._mseError = 0;
		this._state = 'open';
		addTimer(() => {
			dispatch(el, new Event('loadstart'));
			dispatch(this, new Event('sourceopen'));
		}, 0, [], false);
	}
	_detach() {
		const el = this._el;
		for (const b of this.sourceBuffers._l) {
			timers.delete(b._timer);
			b.updating = false;
			b._ms = null;
		}
		this.sourceBuffers._set([]);
		this.activeSourceBuffers._set([]);
		this._state = 'closed';
		this._duration = NaN;
		this._el = null;
		this._live = null;
		if (el) {
			el._ms = null;
			api.player(el, M_CLOSE, 0);
			addTimer(() => dispatch(el, new Event('emptied')), 0, [],
				false);
		}
		addTimer(() => dispatch(this, new Event('sourceclose')), 0, [],
			false);
	}
}
handlers(MediaSource.prototype, ['sourceopen', 'sourceended',
	'sourceclose']);
html('HTMLSourceElement', ['source']);
reflect(HTMLSourceElement, ['src'], 'url');
reflect(HTMLSourceElement, ['type', 'srcset', 'sizes', 'media']);
html('HTMLTrackElement', ['track']);
html('HTMLPictureElement', ['picture']);
html('HTMLObjectElement', ['object']);
html('HTMLEmbedElement', ['embed']);
html('HTMLMapElement', ['map']);
html('HTMLDataElement', ['data']);
html('HTMLTimeElement', ['time']);
reflect(HTMLTimeElement, ['dateTime', 'datetime']);
html('HTMLModElement', ['ins', 'del']);
html('HTMLMenuElement', ['menu']);
html('HTMLUnknownElement', []);
g.HTMLElement = HTMLElement;

/* Custom elements: a registry; defined classes upgrade new elements
 * made by createElement() and the parser's ones at define(). */
const customs = new Map();
/* The elements below n that may be custom: a selector of the defined
 * names (and customized built-ins), not a wrapper for every element */
let customSel = '';
const customEsc = [];
function customsIn(n) {
	if (!customs.size)
		return [];
	if (!api.first(n) && !api.shadows(n).length)
		return [];
	if (!customSel)
		customSel = customEsc.join(', ') + ', [is]';
	return deepQuery(n, customSel);
}
/* query() in shadow trees too */
function deepQuery(n, sel) {
	const a = query(n, sel, 0);
	for (const r of api.shadows(n))
		a.push(...query(r, sel, 0));
	return a;
}
const observed = new Map();	/* name: the attributes it observes */
const built = new WeakSet();	/* custom elements constructed */
const NONE = new Set();
const customElements = {
	define(name, cls) {
		if (customs.has(name))
			throw new DOMException(name + ' already defined',
				'NotSupportedError');
		customs.set(name, cls);
		customEsc.push(escapeIdent(name));
		customSel = '';
		let o = [];
		try {
			o = cls.observedAttributes || [];
		} catch (e) {
			report(e);
		}
		observed.set(name, new Set(Array.from(o, String)));
		for (const el of deepQuery(document, escapeIdent(name)))
			upgrade(el, cls);
		const w = whenDefined.get(name);
		if (w)
			w.forEach((r) => r(cls));
	},
	get(name) { return customs.get(name); },
	whenDefined(name) {
		if (customs.has(name))
			return Promise.resolve(customs.get(name));
		return new Promise((r) => {
			if (!whenDefined.has(name))
				whenDefined.set(name, []);
			whenDefined.get(name).push(r);
		});
	},
	upgrade(root) { upgradeTree(root); },
};
const whenDefined = new Map();

function callback(el, name, ...args) {
	if (typeof el[name] === 'function')
		try {
			el[name](...args);
		} catch (e) {
			report(e);
		}
}

/* Construct a custom element in place: its constructor, its observed
 * attributes, connectedCallback when in the page */
function upgrade(el, cls) {
	if (built.has(el))
		return;
	built.add(el);
	if (Object.getPrototypeOf(el) !== cls.prototype)
		Object.setPrototypeOf(el, cls.prototype);
	const saved = constructing;
	constructing = el;
	try {
		/* the class's constructor body, on the existing element */
		Reflect.construct(cls, [], cls);
	} catch (e) {
		report(e);
		return;
	} finally {
		constructing = saved;
	}
	api.defined(el);
	for (const a of observed.get(api.name(el)) || NONE) {
		const v = api.getAttr(el, a);
		if (v !== null && v !== undefined)
			callback(el, 'attributeChangedCallback', a, null, v, null);
	}
	if (el.isConnected)
		callback(el, 'connectedCallback');
}

/* The defined custom elements of a new subtree (innerHTML, a clone, an
 * import), unless it is a template's content or another document's:
 * those wait */
function upgradeTree(root) {
	if (!customs.size || !root)
		return;
	const t = api.type(root);
	if ((t !== S_EL && t !== S_FRAG && t !== S_DOC) ||
	    (t !== S_DOC && api.ownerDoc(root) !== document) ||
	    (t === S_DOC && root !== document))
		return;
	for (const el of t === S_EL ? [root, ...customsIn(root)] :
	    customsIn(root)) {
		const c = customs.get(api.name(el));
		if (c && !built.has(el))
			upgrade(el, c);
	}
}

function disconnected(n) {
	for (const el of [n, ...customsIn(n)])
		if (built.has(el))
			callback(el, 'disconnectedCallback');
}

/* Custom element reactions around the natives that change the tree:
 * every path of dom.js goes through them */
{
	const setAttr = api.setAttr, removeAttr = api.removeAttr;
	const remove = api.remove, clone = api.clone, parse = api.parse;
	const watched = (el, name) => customs.size && built.has(el) &&
		(observed.get(api.name(el)) || NONE).has(name);

	api.setAttr = function (el, name, v) {
		if (!watched(el, name))
			return setAttr(el, name, v);
		const old = api.getAttr(el, name);
		const r = setAttr(el, name, v);
		callback(el, 'attributeChangedCallback', name,
			old === undefined ? null : old, api.getAttr(el, name), null);
		return r;
	};
	api.removeAttr = function (el, name) {
		if (!watched(el, name))
			return removeAttr(el, name);
		const old = api.getAttr(el, name);
		const r = removeAttr(el, name);
		if (old !== null && old !== undefined)
			callback(el, 'attributeChangedCallback', name, old, null,
				null);
		return r;
	};
	api.remove = function (n) {
		const out = customs.size && api.type(n) === S_EL && n.isConnected;
		const r = remove(n);
		if (out)
			disconnected(n);
		return r;
	};
	api.clone = function (n, deep) {
		const c = clone(n, deep);
		upgradeTree(c);
		return c;
	};
	api.parse = function (ctx, html) {
		const f = parse(ctx, html);
		if (!ctx || api.name(ctx) !== 'template')
			upgradeTree(f);
		return f;
	};
}
let constructing = null;
/* HTMLElement's "constructor" for custom element classes */
const HTMLElementCtor = function () {
	if (constructing) {
		const el = constructing;
		constructing = null;
		return el;
	}
	const name = [...customs].find(([, c]) => c === new.target);
	const el = api.createElement(NS_HTML, name ? name[0] : 'div');
	Object.setPrototypeOf(el, new.target.prototype);
	built.add(el);
	api.defined(el);
	return el;
};
HTMLElementCtor.prototype = HTMLElement.prototype;
Object.defineProperty(HTMLElement.prototype, 'constructor', {
	value: HTMLElementCtor, writable: true, configurable: true });
g.HTMLElement = HTMLElementCtor;

api.protoFor = function (type, name, ns) {
	switch (type) {
	case S_DOC: return Document.prototype;
	case S_FRAG:
		if (!name)
			return DocumentFragment.prototype;
		shadowSeen = true;
		return ShadowRoot.prototype;
	case S_DOCTYPE: return DocumentType.prototype;
	case S_TEXT: return Text.prototype;
	case S_COMMENT: return Comment.prototype;
	}
	if (ns === NS_SVG) {
		const svgMap = { svg: SVGSVGElement, image: SVGImageElement, g: SVGGElement,
			path: SVGPathElement, circle: SVGCircleElement, rect: SVGRectElement,
			line: SVGLineElement, polygon: SVGPolygonElement, polyline: SVGPolylineElement,
			text: SVGTextElement, use: SVGUseElement, defs: SVGDefsElement,
			clippath: SVGClipPathElement, mask: SVGMaskElement, symbol: SVGSymbolElement,
			foreignobject: SVGForeignObjectElement };
		return (svgMap[name.toLowerCase()] || SVGElement).prototype;
	}
	if (ns !== NS_HTML)
		return ns === 3 ? MathMLElement.prototype : Element.prototype;
	const c = customs.get(name);
	if (c)
		return c.prototype;
	return (CLASSES[name] || (name.includes('-') ? HTMLElement :
		/^(abbr|address|article|aside|b|bdi|bdo|cite|code|dd|dfn|dt|em|figcaption|figure|footer|header|hgroup|i|kbd|main|mark|nav|noscript|rp|rt|ruby|s|samp|search|section|small|strong|sub|summary|sup|u|var|wbr|center|big|tt|acronym|strike|nobr|noembed|noframes|plaintext|marquee)$/
		.test(name) ? HTMLElement : HTMLUnknownElement)).prototype;
};

/* Geometry */
class DOMRectReadOnly {
	constructor(x = 0, y = 0, width = 0, height = 0) {
		this.x = x;
		this.y = y;
		this.width = width;
		this.height = height;
	}
	get top() { return Math.min(this.y, this.y + this.height); }
	get left() { return Math.min(this.x, this.x + this.width); }
	get right() { return Math.max(this.x, this.x + this.width); }
	get bottom() { return Math.max(this.y, this.y + this.height); }
	toJSON() {
		return { x: this.x, y: this.y, width: this.width,
			height: this.height, top: this.top, left: this.left,
			right: this.right, bottom: this.bottom };
	}
	static fromRect(r = {}) {
		return new this(r.x, r.y, r.width, r.height);
	}
}
class DOMRect extends DOMRectReadOnly {}

/* Document */

/* document.all: falsy and typeof "undefined", but not undefined (HTML's
 * IsHTMLDDA); polymer-resin tells values from it */
const htmlAll = api.htmlAll();
Object.defineProperties(htmlAll, {
	length: { get: () => query(document, '*', 0).length },
	item: { value: (i) => htmlAll(i) },
	namedItem: { value: (name) => query(document, '[id="' + String(name)
		.replace(/["\\]/g, '\\$&') + '"], [name="' + String(name)
		.replace(/["\\]/g, '\\$&') + '"]', 1)[0] || null },
});

/* An XML document (DOMParser, responseXML): names keep their case,
 * a SyntaxError when it is not well formed */
const XML_TYPE = /^(?:text|application)\/xml$|\+xml$/;
function xmlDocument(s, type) {
	const d = api.newDocument(s, true);
	d._type = type;
	return d;
}

class DOMParser {
	parseFromString(s, type) {
		type = String(type);
		if (!XML_TYPE.test(type))
			return api.newDocument(str(s));
		try {
			return xmlDocument(str(s), type);
		} catch (e) {
			/* no exception: a document that says why, as the
			 * browsers' (Firefox's namespace, jQuery looks for
			 * the element) */
			return xmlDocument('<parsererror xmlns="http://www.' +
				'mozilla.org/newlayout/xml/parsererror.xml">' +
				String(e.message).replace(/[<&]/g, (c) =>
				c === '<' ? '&lt;' : '&amp;') + '</parsererror>',
				type);
		}
	}
}

class XMLSerializer {
	serializeToString(n) { return api.serialize(check(n), true); }
}

let readyState = 'loading';
let activeElement = null;

/* document.head and .body: a child of the root <html> */
function htmlChild(doc, a, b) {
	const h = api.root(doc);
	if (!h || api.name(h) !== 'html')
		return null;
	for (const c of api.children(h, true)) {
		const n = api.name(c);
		if (n === a || n === b)
			return c;
	}
	return null;
}

function baseURL(doc, href) {
	const b = query(doc, 'base[href]', 1)[0];
	return b ? api.resolve(href, api.getAttr(b, 'href')) || href : href;
}

const baseOf = { gen: -1, href: '', url: '' };

class Document extends Node {
	get documentElement() { return api.root(this); }
	get rootElement() {
		const r = api.root(this);
		return r && api.ns(r) === NS_SVG && api.name(r) === 'svg' ? r : null;
	}
	get head() {
		return htmlChild(this, 'head');
	}
	get body() {
		return htmlChild(this, 'body', 'frameset');
	}
	set body(b) {
		const old = this.body, html = this.documentElement;
		if (old)
			html.replaceChild(b, old);
		else if (html)
			html.appendChild(b);
	}
	get title() {
		const t = query(this, 'title', 1)[0];
		return t ? textOf(t).replace(/[ \t\n\f\r]+/g, ' ').trim() : '';
	}
	set title(v) {
		let t = query(this, 'title', 1)[0];
		if (!t) {
			const h = this.head;
			if (!h)
				return;
			t = api.createElement(NS_HTML, 'title', this);
			api.insert(h, t, null);
		}
		t.textContent = v;
	}
	get URL() { return location.href; }
	get documentURI() { return location.href; }
	get baseURI() {
		/* the page's is asked for each URL a script resolves: kept
		 * while neither its tree nor the address change */
		const g = api.gen(), h = location.href;
		if (this !== document)
			return baseURL(this, h);
		if (g !== baseOf.gen || h !== baseOf.href) {
			baseOf.url = baseURL(this, h);
			baseOf.gen = g;
			baseOf.href = h;
		}
		return baseOf.url;
	}
	get location() { return location; }
	set location(v) { location.href = v; }
	get domain() { return location.hostname; }
	get referrer() { return docReferrer; }
	get cookie() { return api.cookie(); }
	set cookie(v) { api.cookie(String(v)); }
	get readyState() { return readyState; }
	get characterSet() { return 'UTF-8'; }
	get charset() { return 'UTF-8'; }
	get inputEncoding() { return 'UTF-8'; }
	get contentType() { return this._type || 'text/html'; }
	get compatMode() {
		const d = api.first(this);
		return d && api.type(d) === S_DOCTYPE ? 'CSS1Compat' : 'BackCompat';
	}
	get doctype() {
		for (let k = api.first(this); k; k = api.next(k))
			if (api.type(k) === S_DOCTYPE)
				return k;
		return null;
	}
	get defaultView() { return this === document ? g : (this._view || null); }
	get all() { return htmlAll; }
	/* a focused node of a shadow tree: its host */
	get activeElement() {
		return (activeElement && retarget(activeElement, this)) ||
			this.body;
	}
	get currentScript() { return api.currentScript(); }
	get hidden() { return pageHidden; }
	get visibilityState() { return pageHidden ? 'hidden' : 'visible'; }
	get fullscreenElement() { return null; }
	get scrollingElement() { return this.documentElement; }
	get forms() {
		const a = list(query(this, 'form', 0));
		for (const f of a) {
			f.elements;	/* their controls by name: form.q */
			for (const n of [f.getAttribute('name'), f.id])
				if (n && !(n in a))
					a[n] = f;
		}
		return a;
	}
	get images() { return list(query(this, 'img', 0)); }
	get links() { return list(query(this, 'a[href], area[href]', 0)); }
	get scripts() { return list(query(this, 'script', 0)); }
	/* the style elements' sheets: those of <link> are not read back */
	get styleSheets() {
		return list(list(query(this, 'style', 0)).map(styleSheet));
	}
	get adoptedStyleSheets() { return adoptedView; }
	set adoptedStyleSheets(v) { adoptSheets(Array.from(v)); }
	get implementation() {
		return {
			hasFeature: () => true,
			/* a document of its own, inert: no scripts, no
			 * rendering, nodes move to the page when inserted */
			createHTMLDocument(title) {
				const d = api.newDocument('<!DOCTYPE html><html>' +
					'<head></head><body></body></html>');
				if (title !== undefined)
					d.title = str(title);
				return d;
			},
			createDocument() {
				return api.newDocument('<html><head></head>' +
					'<body></body></html>');
			},
		};
	}
	hasFocus() { return true; }
	getElementById(id) {
		return api.byId(this, String(id));
	}
	getElementsByName(n) {
		return list(query(this, '[name="' + String(n)
			.replace(/["\\]/g, '\\$&') + '"]', 0));
	}
	createElement(name, opts) {
		name = String(name);
		if (!/^(?:[a-zA-Z][^\t\n\f\r \/>\0]*|[:_\u0080-\uffff][-.:\w\u0080-\uffff]*)$/
		    .test(name))
			throw new DOMException('bad element name',
				'InvalidCharacterError');
		/* an XML document's: the name as given, no namespace */
		const el = !this._type ? api.createElement(NS_HTML,
			name.toLowerCase(), this) : api.createElement(this._type ===
			'application/xhtml+xml' ? NS_HTML : 0, name, this);
		const is = opts && (typeof opts === 'string' ? opts : opts.is);
		const c = customs.get(name.toLowerCase()) || (is && customs.get(is));
		if (c && this === document)
			upgrade(el, c);
		return el;
	}
	createElementNS(ns, qname) {
		const i = NS_URI.indexOf(ns);
		const local = String(qname).replace(/^[^:]*:/, '');
		return api.createElement(i > 0 ? i : 0, local, this);
	}
	createTextNode(s) { return api.createText(str(s), this); }
	createComment(s) { return api.createComment(str(s), this); }
	createCDATASection(s) { return api.createText(str(s), this); }
	createDocumentFragment() { return api.createFragment(this); }
	createAttribute(n) { return new Attr(null, String(n).toLowerCase(), '', 0); }
	createEvent(type) {
		const C = { mouseevent: MouseEvent, mouseevents: MouseEvent,
			keyboardevent: KeyboardEvent, keyboardevents: KeyboardEvent,
			customevent: CustomEvent, uievent: UIEvent,
			uievents: UIEvent, focusevent: FocusEvent }
			[String(type).toLowerCase()] || Event;
		const e = new C('');
		return e;
	}
	createRange() { return new Range(this); }
	createTreeWalker(root, what = 0xffffffff, filter = null) {
		return new TreeWalker(root, what, filter);
	}
	createNodeIterator(root, what = 0xffffffff, filter = null) {
		return new TreeWalker(root, what, filter);
	}
	importNode(n, deep) {
		const c = api.clone(check(n), !!deep);
		api.adopt(this, c);
		upgradeTree(c);
		return c;
	}
	adoptNode(n) {
		if (check(n) instanceof ShadowRoot)
			throw new DOMException('a shadow root goes with ' +
				'its host', 'HierarchyRequestError');
		api.adopt(this, n);
		return n;
	}
	write(...s) {
		if (this._view) {
			this._blankBuf = (this._blankBuf || '') + s.join('');
			if (!this._blankOpen)
				flushBlankDoc(this);
			return;
		}
		api.write(s.join(''));
	}
	writeln(...s) { this.write(s.join('') + '\n'); }
	open() {
		if (this._view) {
			this._blankOpen = true;
			this._blankBuf = '';
		}
		return this;
	}
	close() {
		if (this._view && this._blankOpen) {
			this._blankOpen = false;
			flushBlankDoc(this);
		}
	}
	/* in a shadow tree: its host */
	elementFromPoint(x, y) {
		const n = api.hit(+x || 0, +y || 0);
		return n && retarget(n, this);
	}
	elementsFromPoint(x, y) {
		const r = [];
		for (let n = this.elementFromPoint(x, y); n && api.type(n) === S_EL;
		     n = api.parent(n))
			r.push(n);
		return r;
	}
	getSelection() { return g.getSelection(); }
	execCommand(cmd, ui, val) {
		if (!activeElement || !activeElement.isContentEditable)
			return false;
		const ce = _ceHost(activeElement);
		if (!ce) return false;
		const c = String(cmd || '').toLowerCase();
		if (c === 'inserttext') { _ceApplyEdit(ce, 'insertText', val == null ? '' : String(val)); return true; }
		if (c === 'delete') { _ceApplyEdit(ce, 'deleteContentBackward', null); return true; }
		if (c === 'forwarddelete') { _ceApplyEdit(ce, 'deleteContentForward', null); return true; }
		if (c === 'insertlinebreak') { _ceApplyEdit(ce, 'insertLineBreak', null); return true; }
		if (c === 'selectall') { selection.selectAllChildren(ce); _ceFireSelChange(); return true; }
		return false;
	}
	queryCommandSupported(cmd) {
		return /^(inserttext|delete|forwarddelete|insertlinebreak|selectall)$/i.test(String(cmd || ''));
	}
	exitFullscreen() { return Promise.resolve(); }
	startViewTransition(cb) {
		const p = Promise.resolve().then(() => cb && cb());
		return { finished: p, ready: p, updateCallbackDone: p,
			skipTransition() {} };
	}
}
mixin(Document, parentNode);
for (const ev of ['readystatechange', 'DOMContentLoaded', 'click',
	'keydown', 'keyup', 'scroll', 'visibilitychange', 'input', 'change',
	'submit', 'mousedown', 'mouseup', 'focusin', 'focusout'])
	Object.defineProperty(Document.prototype, 'on' + ev.toLowerCase(), {
		get() {
			return (this[HANDLERS] && this[HANDLERS][ev]) || null;
		},
		set(v) {
			(this[HANDLERS] || (this[HANDLERS] = Object.create(null)))[ev] =
				typeof v === 'function' ? v : null;
		},
	});

/* Tree walking */
class TreeWalker {
	constructor(root, what, filter) {
		this.root = root;
		this.whatToShow = what;
		this.filter = filter;
		this.currentNode = root;
		this._started = false;
	}
	_ok(n) {
		if (!(this.whatToShow & (1 << (n.nodeType - 1))))
			return 3;
		const f = this.filter;
		if (!f)
			return 1;
		return typeof f === 'function' ? f(n) : f.acceptNode(n);
	}
	_following(n, skipChildren) {
		if (!skipChildren) {
			const f = api.first(n);
			if (f)
				return f;
		}
		for (; n && n !== this.root; n = api.parent(n)) {
			const s = api.next(n);
			if (s)
				return s;
		}
		return null;
	}
	nextNode() {
		let n = this.currentNode;
		let skip = false;
		while ((n = this._following(n, skip))) {
			const r = this._ok(n);
			if (r === 1)
				return (this.currentNode = n);
			skip = (r === 2);
		}
		return null;
	}
	previousNode() {
		let n = this.currentNode;
		while (n && n !== this.root) {
			let p = api.prev(n);
			if (p) {
				while (api.last(p))
					p = api.last(p);
				n = p;
			} else {
				n = api.parent(n);
			}
			if (n && this._ok(n) === 1)
				return (this.currentNode = n);
		}
		return null;
	}
	parentNode() {
		for (let n = this.currentNode; n && n !== this.root; ) {
			n = api.parent(n);
			if (n && this._ok(n) === 1)
				return (this.currentNode = n);
		}
		return null;
	}
	firstChild() {
		for (let n = api.first(this.currentNode); n; n = api.next(n))
			if (this._ok(n) === 1)
				return (this.currentNode = n);
		return null;
	}
	lastChild() {
		for (let n = api.last(this.currentNode); n; n = api.prev(n))
			if (this._ok(n) === 1)
				return (this.currentNode = n);
		return null;
	}
	nextSibling() {
		for (let n = api.next(this.currentNode); n; n = api.next(n))
			if (this._ok(n) === 1)
				return (this.currentNode = n);
		return null;
	}
	previousSibling() {
		for (let n = api.prev(this.currentNode); n; n = api.prev(n))
			if (this._ok(n) === 1)
				return (this.currentNode = n);
		return null;
	}
	detach() {}
}
const NodeFilter = { FILTER_ACCEPT: 1, FILTER_REJECT: 2, FILTER_SKIP: 3,
	SHOW_ALL: 0xffffffff, SHOW_ELEMENT: 1, SHOW_ATTRIBUTE: 2,
	SHOW_TEXT: 4, SHOW_CDATA_SECTION: 8, SHOW_COMMENT: 128,
	SHOW_DOCUMENT: 256, SHOW_DOCUMENT_TYPE: 512,
	SHOW_DOCUMENT_FRAGMENT: 1024 };

function _nodeLen(n) {
	if (!n) return 0;
	const t = api.type(n);
	if (t === S_TEXT || t === S_COMMENT) return api.data(n).length;
	return api.children(n, false).length;
}
function _childIdx(n) {
	let i = 0;
	for (let p = api.prev(n); p; p = api.prev(p)) i++;
	return i;
}
function _commonAnc(a, b) {
	if (!a) return b || document;
	if (!b || a === b) return a;
	const s = new Set();
	for (let n = a; n; n = api.parent(n)) s.add(n);
	for (let n = b; n; n = api.parent(n)) if (s.has(n)) return n;
	return a;
}
function _cmpPoint(n1, o1, n2, o2) {
	if (n1 === n2) return o1 < o2 ? -1 : o1 > o2 ? 1 : 0;
	if (!n1 || !n2) return 0;
	const pos = n1.compareDocumentPosition(n2);
	if (pos & 16) {
		let c = n2;
		while (c && api.parent(c) !== n1) c = api.parent(c);
		return c && _childIdx(c) < o1 ? 1 : -1;
	}
	if (pos & 8) {
		let c = n1;
		while (c && api.parent(c) !== n2) c = api.parent(c);
		return c && _childIdx(c) < o2 ? -1 : 1;
	}
	return (pos & 4) ? -1 : 1;
}
class Range {
	constructor(doc = document) {
		this.startContainer = this.endContainer = doc;
		this.startOffset = this.endOffset = 0;
		this.collapsed = true;
		this.commonAncestorContainer = doc;
	}
	_sync() {
		this.collapsed = (this.startContainer === this.endContainer && this.startOffset === this.endOffset);
		this.commonAncestorContainer = _commonAnc(this.startContainer, this.endContainer);
	}
	setStart(n, o) {
		if (!n) return;
		o = Math.max(0, Math.min(o | 0, _nodeLen(n)));
		this.startContainer = n;
		this.startOffset = o;
		if (!this.endContainer || rootOf(n) !== rootOf(this.endContainer) ||
		    _cmpPoint(this.startContainer, this.startOffset, this.endContainer, this.endOffset) > 0) {
			this.endContainer = n;
			this.endOffset = o;
		}
		this._sync();
	}
	setEnd(n, o) {
		if (!n) return;
		o = Math.max(0, Math.min(o | 0, _nodeLen(n)));
		this.endContainer = n;
		this.endOffset = o;
		if (!this.startContainer || rootOf(n) !== rootOf(this.startContainer) ||
		    _cmpPoint(this.startContainer, this.startOffset, this.endContainer, this.endOffset) > 0) {
			this.startContainer = n;
			this.startOffset = o;
		}
		this._sync();
	}
	setStartBefore(n) { const p = n && api.parent(n); if (p) this.setStart(p, _childIdx(n)); }
	setStartAfter(n) { const p = n && api.parent(n); if (p) this.setStart(p, _childIdx(n) + 1); }
	setEndBefore(n) { const p = n && api.parent(n); if (p) this.setEnd(p, _childIdx(n)); }
	setEndAfter(n) { const p = n && api.parent(n); if (p) this.setEnd(p, _childIdx(n) + 1); }
	selectNode(n) { this.setStartBefore(n); this.setEndAfter(n); }
	selectNodeContents(n) { if (!n) return; this.startContainer = this.endContainer = n; this.startOffset = 0; this.endOffset = _nodeLen(n); this._sync(); }
	collapse(toStart = false) {
		if (toStart) {
			this.endContainer = this.startContainer;
			this.endOffset = this.startOffset;
		} else {
			this.startContainer = this.endContainer;
			this.startOffset = this.endOffset;
		}
		this._sync();
	}
	compareBoundaryPoints(how, src) {
		if (!src) return 0;
		const aN = (how === 0 || how === 3) ? this.startContainer : this.endContainer;
		const aO = (how === 0 || how === 3) ? this.startOffset : this.endOffset;
		const bN = (how === 0 || how === 1) ? src.startContainer : src.endContainer;
		const bO = (how === 0 || how === 1) ? src.startOffset : src.endOffset;
		return _cmpPoint(aN, aO, bN, bO);
	}
	cloneRange() {
		const r = new Range();
		r.startContainer = this.startContainer; r.startOffset = this.startOffset;
		r.endContainer = this.endContainer; r.endOffset = this.endOffset;
		r._sync();
		return r;
	}
	detach() {}
	createContextualFragment(html) {
		const c = this.startContainer;
		const t = c ? api.type(c) : 0;
		let el = t === S_EL ? c :
			((t === S_TEXT || t === S_COMMENT) && api.parent(c) && api.type(api.parent(c)) === S_EL ? api.parent(c) : null);
		if (!el || (api.ns(el) === NS_HTML && api.name(el) === 'html')) {
			const d = c ? (t === S_DOC ? c : api.ownerDoc(c)) : document;
			el = (d && d.body) || api.createElement(NS_HTML, 'body', d || document);
		}
		return api.parse(el, String(html));
	}
	getBoundingClientRect() {
		let el = this.startContainer;
		if (el && api.type(el) === S_EL) {
			const ch = api.children(el, false)[this.startOffset];
			if (ch && api.type(ch) === S_EL) el = ch;
		} else if (el) {
			el = el.parentElement;
		}
		return el && el.getBoundingClientRect ? el.getBoundingClientRect() : new DOMRect();
	}
	getClientRects() {
		const r = this.getBoundingClientRect();
		return list(r && (r.width > 0 || r.height > 0) ? [r] : []);
	}
	toString() {
		if (this.collapsed || !this.startContainer || !this.endContainer) return '';
		if (this.startContainer === this.endContainer && api.type(this.startContainer) === S_TEXT)
			return api.data(this.startContainer).slice(this.startOffset, this.endOffset);
		const anc = this.commonAncestorContainer;
		if (!anc) return '';
		let out = '';
		const tw = new TreeWalker(anc, NodeFilter.SHOW_TEXT, null);
		for (let tn = tw.nextNode(); tn; tn = tw.nextNode()) {
			const d = api.data(tn);
			const cStart = _cmpPoint(tn, d.length, this.startContainer, this.startOffset);
			const cEnd = _cmpPoint(tn, 0, this.endContainer, this.endOffset);
			if (cStart <= 0 || cEnd >= 0) continue;
			const lo = tn === this.startContainer ? this.startOffset : 0;
			const hi = tn === this.endContainer ? this.endOffset : d.length;
			if (hi > lo) out += d.slice(lo, hi);
		}
		return out;
	}
	deleteContents() {
		if (this.collapsed || !this.startContainer || !this.endContainer) return;
		if (this.startContainer === this.endContainer) {
			const c = this.startContainer;
			if (api.type(c) === S_TEXT || api.type(c) === S_COMMENT) {
				c.deleteData(this.startOffset, this.endOffset - this.startOffset);
			} else {
				const ch = api.children(c, false);
				for (let i = this.endOffset - 1; i >= this.startOffset; i--)
					if (ch[i]) api.remove(ch[i]);
			}
			this.collapse(true);
			return;
		}
		const anc = this.commonAncestorContainer;
		const toRemove = [];
		if (anc) {
			const tw = new TreeWalker(anc, NodeFilter.SHOW_ALL, null);
			for (let n = tw.nextNode(); n; n = tw.nextNode()) {
				if (n === this.startContainer || n === this.endContainer ||
				    n.contains(this.startContainer) || n.contains(this.endContainer))
					continue;
				if (_cmpPoint(n, 0, this.startContainer, this.startOffset) >= 0 &&
				    _cmpPoint(n, _nodeLen(n), this.endContainer, this.endOffset) <= 0)
					toRemove.push(n);
			}
		}
		if (api.type(this.startContainer) === S_TEXT) {
			const len = api.data(this.startContainer).length;
			if (this.startOffset < len)
				this.startContainer.deleteData(this.startOffset, len - this.startOffset);
		}
		if (api.type(this.endContainer) === S_TEXT && this.endOffset > 0) {
			this.endContainer.deleteData(0, this.endOffset);
		}
		for (const n of toRemove) if (api.parent(n)) api.remove(n);
		this.collapse(true);
	}
	extractContents() { const f = api.createFragment(); this.deleteContents(); return f; }
	cloneContents() { return api.createFragment(); }
	insertNode(n) {
		const c = this.startContainer;
		if (!c) return;
		if (api.type(c) === S_TEXT) {
			const p = api.parent(c);
			if (!p) return;
			if (this.startOffset <= 0) insert(p, n, c);
			else if (this.startOffset >= api.data(c).length) insert(p, n, api.next(c));
			else { const rest = c.splitText(this.startOffset); insert(p, n, rest); }
		} else {
			const ch = api.children(c, false);
			insert(c, n, ch[this.startOffset] || null);
		}
	}
	surroundContents() {}
}
Range.START_TO_START = 0; Range.START_TO_END = 1; Range.END_TO_END = 2; Range.END_TO_START = 3;
Range.prototype.START_TO_START = 0; Range.prototype.START_TO_END = 1;
Range.prototype.END_TO_END = 2; Range.prototype.END_TO_START = 3;

/* Location */
let href = api.url;

/* Where relative URLs start: the document's base, or a worker's URL */
function startURL() {
	return document ? document.baseURI : href;
}

const location = {
	get href() { return href; },
	set href(v) { navigate(String(v), false); },
	assign(v) { navigate(String(v), false); },
	replace(v) { navigate(String(v), true); },
	reload() { api.navigate(href, true); },
	toString() { return href; },
	get ancestorOrigins() {
		if (parentWinId && docReferrer) {
			try {
				return list([new URL(docReferrer).origin]);
			} catch (e) {}
		}
		return list([]);
	},
};
for (const k of ['protocol', 'host', 'hostname', 'port', 'pathname',
	'search', 'hash', 'origin'])
	Object.defineProperty(location, k, {
		get() {
			try {
				return new URL(href)[k];
			} catch (e) {
				return '';
			}
		},
		set(v) {
			const u = new URL(href);
			u[k] = v;
			navigate(u.href, false);
		},
		enumerable: true,
	});

/* A browsing context name that is not this one: a new window */
function newWindow(target) {
	return !!target && !/^_(self|top|parent)$/i.test(target);
}

function _syncHist(push) {
	const flags = (push ? 1 : 0) | (stateIndex > 0 ? 2 : 0) |
		(stateIndex + 1 < states.length ? 4 : 0) | 8;
	api.showURL(href, flags);
}
function navigate(url, replace) {
	const to = api.resolve(href, url) || url;
	const strip = (u) => u.replace(/#.*$/, '');
	if (strip(to) === strip(href) && (to.includes('#') || href.includes('#'))) {
		const old = href;
		href = to;
		if (old !== to) {
			if (replace) {
				states[stateIndex] = { state: null, url: href };
			} else {
				states.splice(stateIndex + 1);
				states.push({ state: null, url: href });
				stateIndex++;
			}
			_syncHist(!replace);
			const h = to.includes('#') ? to.slice(to.indexOf('#') + 1) : '';
			const el = h && document ? document.getElementById(h) : null;
			if (el && el.scrollIntoView) el.scrollIntoView();
			addTimer(() => dispatch(g, new HashChangeEvent('hashchange',
				{ oldURL: old, newURL: to })), 0, [], false);
		}
		return;
	}
	api.navigate(to, replace);
}

/* History: pushState changes the URL scripts see and the host shows (a
 * history entry of its own), with no load; to an address of the page's
 * origin only, as browsers (a SecurityError: the address bar would
 * lie, and the host would take the page for that URL's) */
function rewrite(url) {
	if (url === undefined || url === null || url === '')
		return href;
	const to = api.resolve(href, String(url));
	if (!to)
		throw new DOMException('Invalid URL', 'SyntaxError');
	if (!api.rewritable(href, to))
		throw new DOMException('A history state with the URL ' + to +
			' cannot be created in a document of ' + href,
			'SecurityError');
	return to;
}
const states = [{ state: null, url: href }];
let stateIndex = 0;
const history = {
	get length() { return states.length; },
	get state() { return states[stateIndex].state; },
	get scrollRestoration() { return 'auto'; },
	set scrollRestoration(v) {},
	pushState(state, title, url) {
		href = rewrite(url);
		states.splice(stateIndex + 1);
		states.push({ state, url: href });
		stateIndex++;
		_syncHist(true);
	},
	replaceState(state, title, url) {
		href = rewrite(url);
		states[stateIndex] = { state, url: href };
		_syncHist(false);
	},
	go(n) {
		n = n | 0;
		const to = stateIndex + n;
		if (!n || to < 0 || to >= states.length)
			return;
		const old = href;
		stateIndex = to;
		href = states[to].url;
		_syncHist(false);
		addTimer(() => {
			dispatch(g, new PopStateEvent('popstate', { state: states[to].state }));
			if (old !== href && (old.includes('#') || href.includes('#')))
				dispatch(g, new HashChangeEvent('hashchange', { oldURL: old, newURL: href }));
		}, 0, [], false);
	},
	back() { this.go(-1); },
	forward() { this.go(1); },
};

/* URL and friends */

function percentDecode(s) {
	try {
		return decodeURIComponent(s.replace(/\+/g, ' '));
	} catch (e) {
		return s;
	}
}
function formEncode(s) {
	return encodeURIComponent(s).replace(/%20/g, '+')
		.replace(/[!'()~]/g, (c) => '%' + c.charCodeAt(0).toString(16)
		.toUpperCase());
}

class URLSearchParams {
	constructor(init = '') {
		this._list = [];
		this._url = null;
		if (init instanceof URLSearchParams) {
			this._list = init._list.map((x) => x.slice());
		} else if (typeof init === 'object' && init !== null) {
			if (typeof init[Symbol.iterator] === 'function')
				for (const [k, v] of init)
					this._list.push([String(k), String(v)]);
			else
				for (const k of Object.keys(init))
					this._list.push([k, String(init[k])]);
		} else {
			this._parse(String(init));
		}
	}
	_parse(s) {
		this._list = [];
		for (const part of s.replace(/^\?/, '').split('&'))
			if (part) {
				const i = part.indexOf('=');
				this._list.push(i < 0 ? [percentDecode(part), ''] :
					[percentDecode(part.slice(0, i)),
					 percentDecode(part.slice(i + 1))]);
			}
	}
	_update() {
		if (this._url)
			this._url._search = this._list.length ? '?' + this : '';
	}
	get size() { return this._list.length; }
	append(k, v) {
		this._list.push([String(k), String(v)]);
		this._update();
	}
	delete(k) {
		this._list = this._list.filter((x) => x[0] !== String(k));
		this._update();
	}
	get(k) {
		const x = this._list.find((y) => y[0] === String(k));
		return x ? x[1] : null;
	}
	getAll(k) {
		return this._list.filter((x) => x[0] === String(k)).map((x) => x[1]);
	}
	has(k) { return this._list.some((x) => x[0] === String(k)); }
	set(k, v) {
		k = String(k);
		const i = this._list.findIndex((x) => x[0] === k);
		if (i < 0) {
			this._list.push([k, String(v)]);
		} else {
			this._list[i][1] = String(v);
			this._list = this._list.filter((x, j) => j <= i || x[0] !== k);
		}
		this._update();
	}
	sort() {
		this._list.sort((a, b) => a[0] < b[0] ? -1 : a[0] > b[0] ? 1 : 0);
		this._update();
	}
	forEach(fn, self) {
		for (const [k, v] of this._list)
			fn.call(self, v, k, this);
	}
	keys() { return this._list.map((x) => x[0])[Symbol.iterator](); }
	values() { return this._list.map((x) => x[1])[Symbol.iterator](); }
	entries() {
		return this._list.map((x) => x.slice())[Symbol.iterator]();
	}
	[Symbol.iterator]() { return this.entries(); }
	toString() {
		return this._list.map(([k, v]) => formEncode(k) + '=' +
			formEncode(v)).join('&');
	}
}

const URL_RE = /^([a-zA-Z][a-zA-Z0-9+.-]*:)(?:\/\/(?:([^:@\/]*)(?::([^@\/]*))?@)?(\[[^\]]*\]|[^:\/?#]*)(?::(\d*))?)?([^?#]*)(\?[^#]*)?(#.*)?$/;
const DEFAULT_PORT = { 'http:': '80', 'https:': '443', 'ws:': '80',
	'wss:': '443', 'ftp:': '21' };

/* What createObjectURL() gave a URL to: Blobs, MediaSources */
const objectURLs = new Map();
class URL {
	constructor(url, base) {
		url = String(url);
		let abs;
		if (base !== undefined)
			abs = api.resolve(new URL(String(base)).href, url);
		else if (/^[a-zA-Z][a-zA-Z0-9+.-]*:/.test(url))
			abs = api.resolve(url, url) || url;
		if (!abs || !URL_RE.test(abs))
			throw new TypeError("Invalid URL: '" + url + "'");
		this._set(abs);
	}
	_set(abs) {
		const m = URL_RE.exec(abs);
		this._protocol = m[1].toLowerCase();
		this._username = m[2] || '';
		this._password = m[3] || '';
		this._hostname = (m[4] || '').toLowerCase();
		this._port = m[5] && m[5] !== DEFAULT_PORT[this._protocol] ?
			m[5] : '';
		this._pathname = m[6] || (m[4] !== undefined ? '/' : '');
		this._search = m[7] && m[7] !== '?' ? m[7] : '';
		this._hash = m[8] && m[8] !== '#' ? m[8] : '';
		this._special = m[4] !== undefined;
		this._params = null;
	}
	get href() {
		return this._protocol + (this._special ? '//' +
			(this._username ? this._username + (this._password ? ':' +
			this._password : '') + '@' : '') + this.host : '') +
			this._pathname + this._search + this._hash;
	}
	set href(v) { this._set(new URL(v).href); }
	get protocol() { return this._protocol; }
	set protocol(v) { this._protocol = String(v).replace(/:?$/, ':'); }
	get username() { return this._username; }
	set username(v) { this._username = String(v); }
	get password() { return this._password; }
	set password(v) { this._password = String(v); }
	get host() {
		return this._hostname + (this._port ? ':' + this._port : '');
	}
	set host(v) {
		const m = /^([^:]*)(?::(\d*))?$/.exec(String(v));
		if (m) {
			this._hostname = m[1].toLowerCase();
			this._port = m[2] || '';
		}
	}
	get hostname() { return this._hostname; }
	set hostname(v) { this._hostname = String(v).toLowerCase(); }
	get port() { return this._port; }
	set port(v) { this._port = String(v); }
	get pathname() { return this._pathname; }
	set pathname(v) {
		v = String(v);
		this._pathname = v.startsWith('/') ? v : '/' + v;
	}
	get search() { return this._search; }
	set search(v) {
		v = String(v);
		this._search = v === '' || v === '?' ? '' :
			v.startsWith('?') ? v : '?' + v;
		if (this._params)
			this._params._parse(this._search);
	}
	get searchParams() {
		if (!this._params) {
			this._params = new URLSearchParams(this._search);
			this._params._url = this;
		}
		return this._params;
	}
	get hash() { return this._hash; }
	set hash(v) {
		v = String(v);
		this._hash = v === '' || v === '#' ? '' :
			v.startsWith('#') ? v : '#' + v;
	}
	get origin() {
		return this._special ? this._protocol + '//' + this.host : 'null';
	}
	toString() { return this.href; }
	toJSON() { return this.href; }
	static canParse(u, b) {
		try {
			new URL(u, b);
			return true;
		} catch (e) {
			return false;
		}
	}
	static parse(u, b) {
		try {
			return new URL(u, b);
		} catch (e) {
			return null;
		}
	}
	static createObjectURL(o) {
		const r = crypto.getRandomValues(new Uint8Array(16));
		const h = [...r].map((x) => (x + 256).toString(16).slice(1)).join('');
		const u = 'blob:' + location.origin + '/' + h.slice(0, 8) + '-' +
			h.slice(8, 12) + '-' + h.slice(12, 16) + '-' + h.slice(16, 20) +
			'-' + h.slice(20);
		objectURLs.set(u, o);
		try {
			const l = localURL(u);
			if (l && l.body && l.body.length && api.blobPut)
				api.blobPut(u, l.body);
		} catch (e) {}
		return u;
	}
	static revokeObjectURL(u) {
		const s = String(u);
		objectURLs.delete(s);
		try { if (api.blobDel) api.blobDel(s); } catch (e) {}
	}
}

/* Text encoding */
/* Bytes are Uint8Arrays; UTF-8 is native */
function asBytes(b) {
	if (!b || typeof b !== 'object') return null;
	if (b instanceof Uint8Array) return b;
	if (typeof Blob !== 'undefined' && b instanceof Blob) return b._b;
	if (b._b && b._b !== b) {
		const inner = asBytes(b._b);
		if (inner) return inner;
	}
	if (b instanceof ArrayBuffer) return new Uint8Array(b);
	if (ArrayBuffer.isView(b))
		return new Uint8Array(b.buffer, b.byteOffset, b.byteLength);
	if (b.buffer && typeof b.byteLength === 'number') {
		const off = typeof b.byteOffset === 'number' ? b.byteOffset : 0;
		try { return new Uint8Array(b.buffer, off, b.byteLength); } catch (_) {}
	}
	return null;
}
/* A latin1 string's bytes (data: URLs, atob()); UTF-8 beyond latin1 */
function latin1Bytes(s) {
	const a = new Uint8Array(s.length);
	for (let i = 0; i < s.length; i++) {
		const c = s.charCodeAt(i);
		if (c > 255)
			return new Uint8Array(api.utf8Encode(s));
		a[i] = c;
	}
	return a;
}
/* A copy of the bytes as an ArrayBuffer of their own */
function bufferOf(b) {
	return b.buffer.slice(b.byteOffset, b.byteOffset + b.byteLength);
}
class TextEncoder {
	get encoding() { return 'utf-8'; }
	encode(s = '') { return new Uint8Array(api.utf8Encode(String(s))); }
	encodeInto(s, dest) {
		const a = this.encode(s);
		const n = Math.min(a.length, dest.length);
		dest.set(a.subarray(0, n));
		return { read: s.length, written: n };
	}
}
class TextDecoder {
	constructor(label = 'utf-8', opts = {}) {
		const l = String(label).trim().toLowerCase();
		this.encoding = l === 'utf8' || l === 'unicode-1-1-utf-8' ?
			'utf-8' : l;
		this.fatal = !!opts.fatal;
		this.ignoreBOM = !!opts.ignoreBOM;
		this._rest = null;
	}
	decode(buf, opts = {}) {
		let a = buf ? asBytes(buf) : new Uint8Array(0);
		if (!a)
			throw new TypeError('decode: not bytes');
		if (this.encoding !== 'utf-8') {
			let s = '';
			for (let i = 0; i < a.length; i += 8192)
				s += String.fromCharCode.apply(null,
					a.subarray(i, i + 8192));
			return s;
		}
		if (this._rest) {
			const j = new Uint8Array(this._rest.length + a.length);
			j.set(this._rest);
			j.set(a, this._rest.length);
			a = j;
			this._rest = null;
		}
		if (opts.stream) {
			/* a sequence cut at the end waits for the next bytes */
			let i = a.length - 1, k = 0;
			while (i >= 0 && k < 3 && (a[i] & 0xc0) === 0x80) {
				i--;
				k++;
			}
			if (i >= 0 && a[i] >= 0xc0) {
				const need = a[i] >= 0xf0 ? 4 : a[i] >= 0xe0 ? 3 : 2;
				if (a.length - i < need) {
					this._rest = a.slice(i);
					a = a.subarray(0, i);
				}
			}
		}
		return api.utf8Decode(a);
	}
}

/* Base64: binary strings */
const B64 = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/';
function btoa(s) {
	s = String(s);
	let out = '';
	for (let i = 0; i < s.length; i += 3) {
		const a = s.charCodeAt(i), b = s.charCodeAt(i + 1),
			c = s.charCodeAt(i + 2);
		if (a > 255 || b > 255 || c > 255)
			throw new DOMException('not Latin1', 'InvalidCharacterError');
		const n = (a << 16) | ((b || 0) << 8) | (c || 0);
		out += B64[n >> 18 & 63] + B64[n >> 12 & 63] +
			(isNaN(b) ? '=' : B64[n >> 6 & 63]) +
			(isNaN(c) ? '=' : B64[n & 63]);
	}
	return out;
}
function atob(s) {
	s = String(s).replace(/[\t\n\f\r ]/g, '');
	if (s.length % 4 === 0)
		s = s.replace(/==?$/, '');
	if (s.length % 4 === 1 || /[^A-Za-z0-9+\/]/.test(s))
		throw new DOMException('bad base64', 'InvalidCharacterError');
	let out = '', bits = 0, n = 0;
	for (const ch of s) {
		n = (n << 6) | B64.indexOf(ch);
		bits += 6;
		if (bits >= 8) {
			bits -= 8;
			out += String.fromCharCode((n >> bits) & 255);
		}
	}
	return out;
}

/* Blobs and form data, enough for the usual uses */
class Blob {
	constructor(parts = [], opts = {}) {
		const l = [...parts].map((p) => {
			if (p instanceof Blob || (p && p._b instanceof Uint8Array)) return p._b;
			const u = asBytes(p);
			return u || new TextEncoder().encode(p);
		});
		this._b = new Uint8Array(l.reduce((n, b) => n + b.length, 0));
		let n = 0;
		for (const b of l) {
			this._b.set(b, n);
			n += b.length;
		}
		this.type = opts.type ? String(opts.type).toLowerCase() : '';
	}
	get size() { return this._b.length; }
	text() { return Promise.resolve(api.utf8Decode(this._b)); }
	arrayBuffer() { return Promise.resolve(bufferOf(this._b)); }
	bytes() { return Promise.resolve(this._b.slice()); }
	slice(a, b, type) { return new Blob([this._b.slice(a, b)], { type }); }
	stream() { return new Response(this._b).body; }
	get [Symbol.toStringTag]() { return 'Blob'; }
}
class File extends Blob {
	constructor(parts, name, opts = {}) {
		super(parts, opts);
		this.name = String(name);
		this.lastModified = opts.lastModified || Date.now();
	}
}
function _blobBytes(blob) {
	return blob && blob._b ? blob._b : (asBytes(blob) || new Uint8Array(0));
}
class FileReader extends EventTarget {
	constructor() {
		super();
		this.readyState = 0;
		this.result = null;
		this.error = null;
		this._aborted = false;
	}
	_finish(val, total) {
		this._aborted = false;
		addTimer(() => {
			if (this._aborted) return;
			const pe = { lengthComputable: true, loaded: total, total };
			dispatch(this, new ProgressEvent('loadstart', pe));
			this.readyState = 2;
			this.result = val;
			dispatch(this, new ProgressEvent('progress', pe));
			dispatch(this, new ProgressEvent('load', pe));
			dispatch(this, new ProgressEvent('loadend', pe));
		}, 0, [], false);
	}
	readAsArrayBuffer(blob) {
		const b = _blobBytes(blob);
		this.readyState = 1;
		this._finish(bufferOf(b), b.length);
	}
	readAsText(blob) {
		const b = _blobBytes(blob);
		this.readyState = 1;
		this._finish(api.utf8Decode(b), b.length);
	}
	readAsBinaryString(blob) {
		const b = _blobBytes(blob);
		this.readyState = 1;
		let s = '';
		for (let i = 0; i < b.length; i += 8192)
			s += String.fromCharCode.apply(null, b.subarray(i, i + 8192));
		this._finish(s, b.length);
	}
	readAsDataURL(blob) {
		const b = _blobBytes(blob);
		const mime = (blob && blob.type) || 'application/octet-stream';
		this.readyState = 1;
		this._finish('data:' + mime + ';base64,' + bytesB64(b), b.length);
	}
	abort() {
		this._aborted = true;
		this.readyState = 2;
		dispatch(this, new ProgressEvent('abort'));
		dispatch(this, new ProgressEvent('loadend'));
	}
}
FileReader.EMPTY = 0; FileReader.LOADING = 1; FileReader.DONE = 2;
class FileReaderSync {
	readAsArrayBuffer(blob) { return bufferOf(_blobBytes(blob)); }
	readAsText(blob) { return api.utf8Decode(_blobBytes(blob)); }
	readAsBinaryString(blob) {
		const b = _blobBytes(blob);
		let s = '';
		for (let i = 0; i < b.length; i += 8192)
			s += String.fromCharCode.apply(null, b.subarray(i, i + 8192));
		return s;
	}
	readAsDataURL(blob) {
		const b = _blobBytes(blob);
		const mime = (blob && blob.type) || 'application/octet-stream';
		return 'data:' + mime + ';base64,' + bytesB64(b);
	}
}
for (const ev of ['loadstart', 'progress', 'abort', 'error', 'load', 'loadend'])
	Object.defineProperty(FileReader.prototype, 'on' + ev, {
		get() { return (this[HANDLERS] && this[HANDLERS][ev]) || null; },
		set(v) {
			(this[HANDLERS] || (this[HANDLERS] = Object.create(null)))[ev] =
				typeof v === 'function' ? v : null;
		},
		configurable: true,
	});
class FormData {
	constructor(form, submitter) {
		this._list = [];
		if (!form)
			return;
		for (const e of form.elements) {
			const name = e.name;
			if (!name || e.disabled || e.closest('datalist'))
				continue;
			const t = e.type;
			if (/^(submit|image|button|reset)$/.test(t) && e !== submitter)
				continue;
			if (/^(checkbox|radio)$/.test(t) && !e.checked)
				continue;
			if (e.localName === 'select') {
				for (const o of e.options)
					if (o.selected)
						this._list.push([name, o.value]);
				continue;
			}
			if (t === 'file') {
				for (const f of e.files)
					this._list.push([name, f]);
				continue;
			}
			if (e.localName === 'fieldset' ||
			    e.localName === 'object' || e.localName === 'output')
				continue;
			this._list.push([name, e.value]);
		}
	}
	append(k, v) { this._list.push([String(k), v instanceof Blob ? v : String(v)]); }
	delete(k) { this._list = this._list.filter((x) => x[0] !== k); }
	get(k) {
		const x = this._list.find((y) => y[0] === k);
		return x ? x[1] : null;
	}
	getAll(k) { return this._list.filter((x) => x[0] === k).map((x) => x[1]); }
	has(k) { return this._list.some((x) => x[0] === k); }
	set(k, v) {
		this.delete(k);
		this.append(k, v);
	}
	forEach(fn, self) {
		for (const [k, v] of this._list)
			fn.call(self, v, k, this);
	}
	keys() { return this._list.map((x) => x[0])[Symbol.iterator](); }
	values() { return this._list.map((x) => x[1])[Symbol.iterator](); }
	entries() { return this._list.map((x) => x.slice())[Symbol.iterator](); }
	[Symbol.iterator]() { return this.entries(); }
}

/* Network: the host's request is blocking, so the answer is handed
 * over from a timer, after the caller's code has run. */

class Headers {
	constructor(init) {
		this._m = new Map();
		if (init instanceof Headers)
			init.forEach((v, k) => this.append(k, v));
		else if (Array.isArray(init))
			init.forEach(([k, v]) => this.append(k, v));
		else if (init)
			Object.keys(init).forEach((k) => this.append(k, init[k]));
	}
	append(k, v) {
		k = String(k).toLowerCase();
		v = String(v);
		this._m.set(k, this._m.has(k) ? this._m.get(k) + ', ' + v : v);
	}
	set(k, v) { this._m.set(String(k).toLowerCase(), String(v)); }
	get(k) {
		const v = this._m.get(String(k).toLowerCase());
		return v === undefined ? null : v;
	}
	has(k) { return this._m.has(String(k).toLowerCase()); }
	delete(k) { this._m.delete(String(k).toLowerCase()); }
	forEach(fn, self) {
		for (const [k, v] of [...this._m].sort())
			fn.call(self, v, k, this);
	}
	getSetCookie() { return []; }
	keys() { return [...this._m.keys()].sort()[Symbol.iterator](); }
	values() {
		return [...this._m].sort().map((x) => x[1])[Symbol.iterator]();
	}
	entries() { return [...this._m].sort()[Symbol.iterator](); }
	[Symbol.iterator]() { return this.entries(); }
	_raw() {
		let s = '';
		for (const [k, v] of this._m)
			if (TOKEN.test(k) && !FORBIDDEN_HEADER.test(k))
				s += k + ': ' + v.replace(/[\0-\x1f\x7f]/g, ' ') +
					'\r\n';
		return s;
	}
}

function parseHeaders(raw) {
	const h = new Headers();
	for (const line of raw.split(/\r?\n/)) {
		const i = line.indexOf(':');
		if (i > 0 && !/^set-cookie2?$/i.test(line.slice(0, i)))
			h.append(line.slice(0, i).trim(), line.slice(i + 1).trim());
	}
	return h;
}

/* A body: null, a string (sent as UTF-8) or bytes */
function bodyString(b) {
	if (b === undefined || b === null)
		return null;
	if (b instanceof URLSearchParams || typeof b === 'string')
		return String(b);
	if (b instanceof FormData)
		return multipart(b);
	if (b instanceof Blob || (b && b._b instanceof Uint8Array))
		return b._b;
	return asBytes(b) || String(b);
}

/* The content type a body brings, null for none (bytes) */
function bodyType(b) {
	if (b instanceof URLSearchParams)
		return 'application/x-www-form-urlencoded;charset=UTF-8';
	if (b instanceof FormData)
		return 'multipart/form-data; boundary=' + boundary(b);
	if (b instanceof Blob)
		return b.type || null;
	if (b === undefined || b === null || asBytes(b) ||
	    (typeof b === 'object' && typeof b.getReader === 'function'))
		return null;
	return 'text/plain;charset=UTF-8';
}

/* Form data as browsers send it: multipart/form-data (servers read
 * their form fields from it, not from a text/plain body) */
function boundary(fd) {
	if (!fd._boundary)
		fd._boundary = '----SoieFormBoundary' + [...new Uint8Array(
			api.random(12))].map((x) => x.toString(16)
			.padStart(2, '0')).join('');
	return fd._boundary;
}
function multipart(fd) {
	const enc = new TextEncoder(), parts = [], b = boundary(fd);
	const esc = (s) => s.replace(/"/g, '%22').replace(/\r/g, '%0D')
		.replace(/\n/g, '%0A');
	for (const [k, v] of fd._list) {
		let h = '--' + b + '\r\nContent-Disposition: form-data; name="' +
			esc(k) + '"';
		if (v instanceof Blob) {
			h += '; filename="' + esc(v instanceof File ? v.name : 'blob') +
				'"\r\nContent-Type: ' + (v.type || 'application/octet-stream');
			parts.push(enc.encode(h + '\r\n\r\n'), v._b,
				enc.encode('\r\n'));
		} else {
			parts.push(enc.encode(h + '\r\n\r\n' +
				v.replace(/\r\n|\r|\n/g, '\r\n') + '\r\n'));
		}
	}
	parts.push(enc.encode('--' + b + '--\r\n'));
	return new Blob(parts)._b;
}
function bodyText(b) { return typeof b === 'string' ? b : api.utf8Decode(b); }
function bodyBytes(b) {
	return typeof b === 'string' ? new Uint8Array(api.utf8Encode(b)) : b;
}

/* Streams, enough to read a body (fetch's response.body) or a source
 * the page writes to: chunks queue up, read() takes them in order. */
class ReadableStream {
	constructor(src = {}) {
		this._q = [];
		this._wait = [];
		this._done = false;
		this._error = null;
		this.locked = false;
		const c = {
			enqueue: (v) => {
				const w = this._wait.shift();
				if (w)
					w({ value: v, done: false });
				else
					this._q.push(v);
			},
			close: () => {
				this._done = true;
				for (const w of this._wait.splice(0))
					w({ value: undefined, done: true });
			},
			error: (e) => {
				this._error = e || new TypeError('stream error');
				this._done = true;
				for (const w of this._wait.splice(0))
					w(Promise.reject(this._error));
			},
			get desiredSize() { return 1; },
		};
		this._pull = src.pull ? () => src.pull(c) : null;
		this._cancel = src.cancel;
		try {
			if (src.start)
				src.start(c);
		} catch (e) {
			c.error(e);
		}
	}
	_read() {
		if (this._q.length)
			return Promise.resolve({ value: this._q.shift(), done: false });
		if (this._error)
			return Promise.reject(this._error);
		if (this._done)
			return Promise.resolve({ value: undefined, done: true });
		const p = new Promise((r) => this._wait.push(r));
		if (this._pull)
			Promise.resolve().then(this._pull).catch(() => {});
		return p;
	}
	getReader() {
		if (this.locked)
			throw new TypeError('stream locked');
		this.locked = true;
		const s = this;
		return {
			read: () => s._read(),
			releaseLock() { s.locked = false; },
			cancel(r) { return s.cancel(r); },
			get closed() { return Promise.resolve(); },
		};
	}
	cancel(r) {
		this._q = [];
		this._done = true;
		if (this._cancel)
			try {
				this._cancel(r);
			} catch (e) {
				report(e);
			}
		return Promise.resolve();
	}
	async *[Symbol.asyncIterator]() {
		const r = this.getReader();
		for (;;) {
			const { value, done } = await r.read();
			if (done)
				return;
			yield value;
		}
	}
}
class ByteLengthQueuingStrategy {
	constructor(init) {
		if (!init || typeof init !== 'object' || !('highWaterMark' in init))
			throw new TypeError('highWaterMark is required');
		this._hwm = Number(init.highWaterMark);
	}
	get highWaterMark() { return this._hwm; }
	size(chunk) { return chunk ? chunk.byteLength : undefined; }
}
class CountQueuingStrategy {
	constructor(init) {
		if (!init || typeof init !== 'object' || !('highWaterMark' in init))
			throw new TypeError('highWaterMark is required');
		this._hwm = Number(init.highWaterMark);
	}
	get highWaterMark() { return this._hwm; }
	size() { return 1; }
}

const STATUS_TEXT = { 200: 'OK', 201: 'Created', 204: 'No Content',
	301: 'Moved Permanently', 302: 'Found', 304: 'Not Modified',
	400: 'Bad Request', 401: 'Unauthorized', 403: 'Forbidden',
	404: 'Not Found', 500: 'Internal Server Error' };

function _readStreamBytes(rs) {
	const reader = rs.getReader();
	const chunks = [];
	let total = 0;
	function pump() {
		return reader.read().then((res) => {
			if (res.done) {
				const out = new Uint8Array(total);
				let off = 0;
				for (const c of chunks) { out.set(c, off); off += c.length; }
				return out;
			}
			const v = res.value;
			const u = asBytes(v);
			const b = u || (v !== undefined && v !== null ? new TextEncoder().encode(v) : null);
			if (b && b.length) { chunks.push(b); total += b.length; }
			return pump();
		});
	}
	return pump();
}
class Response {
	constructor(body = null, init = {}) {
		const isRS = !!(body && typeof body === 'object' && typeof body.getReader === 'function');
		this._body = isRS ? null : (body === null ? '' : bodyString(body));
		this._stream = isRS ? body : null;
		this._srcStream = isRS ? body : null;
		this._bufP = null;
		this.status = init.status === undefined ? 200 : init.status;
		this.statusText = init.statusText ||
			STATUS_TEXT[this.status] || '';
		this.headers = new Headers(init.headers);
		const type = bodyType(body);
		if (type && !this.headers.has('content-type'))
			this.headers.set('content-type', type);
		this.url = init.url || '';
		this.redirected = false;
		this.type = 'basic';
		this.bodyUsed = false;
	}
	get ok() { return this.status >= 200 && this.status < 300; }
	get body() {
		if (!this._stream) {
			if (this._bufP) {
				const p = this._bufP;
				this._stream = new ReadableStream({ start: (c) => {
					this.bodyUsed = true;
					p.then((u) => {
						if (u && u.length) c.enqueue(u.slice());
						c.close();
					}, (e) => c.error(e));
				} });
			} else {
				const b = this._body;
				this._stream = new ReadableStream({ start: (c) => {
					this.bodyUsed = true;
					if (b && b.length)
						c.enqueue(bodyBytes(b));
					c.close();
				} });
			}
		}
		return this._stream;
	}
	_take() {
		if (this.bodyUsed)
			return Promise.reject(new TypeError('body used'));
		this.bodyUsed = true;
		if (this._bufP)
			return this._bufP;
		if (this._srcStream) {
			this._bufP = _readStreamBytes(this._srcStream).then((u) => {
				this._body = u;
				return u;
			});
			return this._bufP;
		}
		return Promise.resolve(this._body);
	}
	text() { return this._take().then(bodyText); }
	json() { return this.text().then(JSON.parse); }
	arrayBuffer() {
		return this._take().then((b) => bufferOf(bodyBytes(b)));
	}
	bytes() { return this._take().then((b) => bodyBytes(b).slice()); }
	blob() {
		return this._take().then((b) => new Blob([bodyBytes(b)],
			{ type: this.headers.get('content-type') || '' }));
	}
	formData() {
		return this.text().then((s) => {
			const f = new FormData();
			new URLSearchParams(s).forEach((v, k) => f.append(k, v));
			return f;
		});
	}
	clone() {
		if (this._srcStream) {
			if (!this._bufP)
				this._bufP = _readStreamBytes(this._srcStream).then((u) => {
					this._body = u;
					return u;
				});
			const r = new Response(null, this);
			r.url = this.url;
			r._bufP = this._bufP;
			return r;
		}
		const r = new Response(this._body, this);
		r.url = this.url;
		return r;
	}
	static json(v, init) {
		return new Response(JSON.stringify(v), init);
	}
	static error() { return new Response(null, { status: 0 }); }
	static redirect(url, status = 302) {
		return new Response(null, { status, headers: { location: url } });
	}
}

/* A request's state is its own: fetch() reads it, not the properties a
 * page may redefine (YouTube makes a Request of a data: URL holding the
 * player's answer, then gives it another url and method: browsers
 * fetch the data: URL) */
const REQ = Symbol('request');
class Request {
	constructor(input, init = {}) {
		const r = input instanceof Request ? input[REQ] : null;
		const body = init.body !== undefined ? init.body : r && r.body;
		this[REQ] = {
			url: r ? r.url : new URL(String(input), startURL()).href,
			method: method(init.method || (r && r.method) || 'GET'),
			headers: new Headers(init.headers || (r && r.headers)),
			body: bodyString(body),
			credentials: init.credentials || (r && r.credentials) ||
				'same-origin',
			mode: init.mode || (r && r.mode) || 'cors',
			signal: init.signal || (r && r.signal) || null,
		};
		const type = init.body !== undefined ? bodyType(body) : null;
		if (type && !this[REQ].headers.has('content-type'))
			this[REQ].headers.set('content-type', type);
	}
	get url() { return this[REQ].url; }
	get method() { return this[REQ].method; }
	get headers() { return this[REQ].headers; }
	get credentials() { return this[REQ].credentials; }
	get mode() { return this[REQ].mode; }
	get signal() { return this[REQ].signal; }
	get _body() { return this[REQ].body; }
	text() {
		const b = this[REQ].body;
		return Promise.resolve(b === null ? '' : bodyText(b));
	}
	arrayBuffer() {
		const b = this[REQ].body;
		return Promise.resolve(bufferOf(bodyBytes(b === null ? '' : b)));
	}
	json() { return this.text().then(JSON.parse); }
	clone() { return new Request(this); }
}

/* A data: or blob: URL's bytes and type, or null */
function _sniffBlobType(u) {
	if (!u || u.length < 4) return 'application/octet-stream';
	if (u[0] === 0x4f && u[1] === 0x67 && u[2] === 0x67 && u[3] === 0x53) return 'audio/ogg';
	if ((u[0] === 0x49 && u[1] === 0x44 && u[2] === 0x33) || (u[0] === 0xff && (u[1] & 0xe0) === 0xe0)) return 'audio/mpeg';
	if (u.length >= 12 && u[4] === 0x66 && u[5] === 0x74 && u[6] === 0x79 && u[7] === 0x70)
		return (u[8] === 0x4d && u[9] === 0x34 && u[10] === 0x41) ? 'audio/mp4' : 'video/mp4';
	if (u[0] === 0x1a && u[1] === 0x45 && u[2] === 0xdf && u[3] === 0xa3) return 'video/webm';
	if (u.length >= 12 && u[0] === 0x52 && u[1] === 0x49 && u[2] === 0x46 && u[3] === 0x46 &&
	    u[8] === 0x57 && u[9] === 0x41 && u[10] === 0x56 && u[11] === 0x45) return 'audio/wav';
	if (u[0] === 0x66 && u[1] === 0x4c && u[2] === 0x61 && u[3] === 0x43) return 'audio/flac';
	if (u[0] === 0x89 && u[1] === 0x50 && u[2] === 0x4e && u[3] === 0x47) return 'image/png';
	if (u[0] === 0xff && u[1] === 0xd8 && u[2] === 0xff) return 'image/jpeg';
	if (u.length >= 12 && u[0] === 0x52 && u[1] === 0x49 && u[2] === 0x46 && u[3] === 0x46 &&
	    u[8] === 0x57 && u[9] === 0x45 && u[10] === 0x42 && u[11] === 0x50) return 'image/webp';
	if (u[0] === 0x47 && u[1] === 0x49 && u[2] === 0x46 && u[3] === 0x38) return 'image/gif';
	if (u[0] === 0x3c) return 'image/svg+xml';
	return 'application/octet-stream';
}
function localURL(url) {
	if (!/^blob:/i.test(url))
		return dataURL(url);
	const clean = String(url).replace(/#.*/, '');
	const b = objectURLs.get(clean);
	if (b && (b instanceof Blob || b._b instanceof Uint8Array))
		return { body: b._b, type: b.type || _sniffBlobType(b._b) };
	if (api.blobGet) {
		try {
			const raw = api.blobGet(clean);
			const u = asBytes(raw);
			if (u && u.length)
				return { body: u, type: _sniffBlobType(u) };
		} catch (e) {}
	}
	return null;
}
/* A data: URL's bytes and type, or null */
function dataURL(url) {
	const m = /^data:([^,]*?)(;base64)?,(.*)$/is.exec(url);
	if (!m)
		return null;
	let body;
	try {
		body = latin1Bytes(m[2] ? atob(m[3].replace(/\s+/g, '')) :
			unescape(m[3]));
	} catch (e) {
		return null;
	}
	return { body, type: m[1] || 'text/plain;charset=US-ASCII' };
}

/* request() gives a response's body as an ArrayBuffer, text() decodes
 * it. */
/*
 * Requests from scripts, as browsers make them: an Origin header off
 * the page's origin, a preflight for what a form could not send, and
 * the answer readable only when the other origin allows it (CORS).
 * script.c decides all that from the origin it knows: a page may
 * rewrite what this file reaches (URL, Headers), here are only the
 * arguments. credentials: 'omit', 'same-origin' (the default) or
 * 'include'; mode 'no-cors' gives an opaque answer.
 * Returns the response, null for a network error.
 */
const TOKEN = /^[!#$%&'*+.^_`|~0-9A-Za-z-]+$/;
const FORBIDDEN_HEADER = /^(accept-charset|accept-encoding|access-control-request-headers|access-control-request-method|connection|content-length|cookie|cookie2|date|dnt|expect|host|keep-alive|origin|referer|set-cookie|te|trailer|transfer-encoding|upgrade|via|proxy-.*|sec-.*)$/i;

function method(m) {
	m = String(m);
	if (!TOKEN.test(m))
		throw new TypeError("'" + m + "' is not a valid method");
	const u = m.toUpperCase();
	if (/^(CONNECT|TRACE|TRACK)$/.test(u))
		throw new TypeError("'" + m + "' is a forbidden method");
	return /^(DELETE|GET|HEAD|OPTIONS|POST|PUT|PATCH)$/.test(u) ? u : m;
}

/* script.c's arguments: R_OMIT 1, R_INCLUDE 2, R_NO_CORS 4 */
function requestArgs(m, url, headers, body, credentials = 'same-origin',
	mode = 'cors') {
	return [m, url, headers._raw(), body,
		(credentials === 'omit' ? 1 : credentials === 'include' ? 2 : 0) |
		(mode === 'no-cors' ? 4 : 0)];
}

function doRequest(...a) {
	return api.request(...requestArgs(...a));
}

/* Requests out in the background, by id: what to call with the answer */
const out = new Map();
api.received = function (id, r) {
	const f = out.get(id);
	out.delete(id);
	if (f)
		f(r);
};

function doRequestAsync(...a) {
	return new Promise((resolve) => {
		out.set(api.requestAsync(...requestArgs(...a)), resolve);
	});
}

function fetch(input, init = {}) {
	let req;
	try {
		req = new Request(input, init);
	} catch (e) {
		return Promise.reject(e);
	}
	return new Promise((resolve, reject) => {
		if (req.signal && req.signal.aborted) {
			reject(new DOMException('aborted', 'AbortError'));
			return;
		}
		addTimer(() => {
			if (req.signal && req.signal.aborted) {
				reject(new DOMException('aborted', 'AbortError'));
				return;
			}
			if (/^(data|blob):/i.test(req.url)) {
				/* no network: the URL holds the bytes */
				const d = localURL(req.url);
				if (d)
					answered({ status: 200, url: req.url, body: d.body,
						headers: 'content-type: ' + d.type + '\r\n' });
				else
					reject(new TypeError('Failed to fetch'));
				return;
			}
			const h = req.headers;
			const netFetch = () => doRequestAsync(req.method, req.url, h, req._body,
				req.credentials, req.mode).then(answered, () =>
				reject(new TypeError('Failed to fetch')));
			if (!api.worker && _swContainer && _swContainer._controller &&
			    _swContainer._controller._wid &&
			    /^(https?|file):/i.test(req.url)) {
				_swInterceptFetch(req).then((swRes) => {
					if (swRes) {
						if (req.signal && req.signal.aborted) {
							reject(new DOMException('aborted', 'AbortError'));
							return;
						}
						resolve(swRes);
					} else {
						netFetch();
					}
				}, () => netFetch());
				return;
			}
			netFetch();
		}, 0, [], false);
		function answered(r) {
			if (req.signal && req.signal.aborted) {
				reject(new DOMException('aborted', 'AbortError'));
				return;
			}
			if (!r) {
				reject(new TypeError('Failed to fetch'));
				return;
			}
			if (r.opaque) {
				const o = new Response(null, { status: 200 });
				o.status = 0;
				o.type = 'opaque';
				resolve(o);
				return;
			}
			const res = new Response(r.body === '' ? null : r.body, {
				status: r.status,
				headers: parseHeaders(r.headers) });
			res.url = r.url;
			res.redirected = r.url !== req.url;
			resolve(res);
		}
	});
}

/* XMLHttpRequest's ancestors, as browsers have them: ad scripts test
 * that they are there (linuxize.com's left the page for an error) */
class XMLHttpRequestEventTarget extends EventTarget {}
class XMLHttpRequestUpload extends XMLHttpRequestEventTarget {}

class XMLHttpRequest extends XMLHttpRequestEventTarget {
	constructor() {
		super();
		this.readyState = 0;
		this.status = 0;
		this.statusText = '';
		this._raw = null;
		this._text = null;
		this._xml = undefined;
		this.responseType = '';
		this.responseURL = '';
		this.timeout = 0;
		this.withCredentials = false;
		this.upload = new XMLHttpRequestUpload();
		this._headers = new Headers();
		this._resHeaders = new Headers();
		this._aborted = false;
		for (const ev of ['readystatechange', 'load', 'error', 'abort',
			'loadend', 'loadstart', 'progress', 'timeout'])
			this['on' + ev] = null;
	}
	get response() {
		if (this.responseType === 'json') {
			try {
				return JSON.parse(this.responseText);
			} catch (e) {
				return null;
			}
		}
		if (this.responseType === 'arraybuffer')
			return this._raw ? bufferOf(this._raw) : null;
		if (this.responseType === 'blob')
			return new Blob(this._raw ? [this._raw] : []);
		if (this.responseType === 'document')
			return this.responseXML;
		return this.responseText;
	}
	/* The answer as a document, parsed when first asked: XML by its
	 * type (none is text/xml), HTML only when responseType asks for a
	 * document; null for anything else and for XML not well formed. */
	get responseXML() {
		if (this.readyState !== 4 || !this._raw ||
		    (this.responseType !== '' && this.responseType !== 'document'))
			return null;
		if (this._xml === undefined) {
			const t = String(this._mime ||
				this._resHeaders.get('content-type') || 'text/xml')
				.split(';')[0].trim().toLowerCase();
			this._xml = null;
			try {
				if (XML_TYPE.test(t))
					this._xml = xmlDocument(this.responseText, t);
				else if (t === 'text/html' &&
					 this.responseType === 'document')
					this._xml = api.newDocument(this.responseText);
			} catch (e) {
			}
		}
		return this._xml;
	}
	get responseText() {
		if (this._text === null)
			this._text = this._raw ? api.utf8Decode(this._raw) : '';
		return this._text;
	}
	open(m, url, async = true) {
		this._method = method(m);
		this._url = new URL(String(url), startURL()).href;
		this._async = async !== false;
		this._headers = new Headers();
		this._aborted = false;
		this._state(1);
	}
	setRequestHeader(k, v) { this._headers.append(k, v); }
	overrideMimeType(m) { this._mime = String(m); }
	getResponseHeader(k) { return this._resHeaders.get(k); }
	getAllResponseHeaders() {
		let s = '';
		this._resHeaders.forEach((v, k) => { s += k + ': ' + v + '\r\n'; });
		return s;
	}
	abort() {
		this._aborted = true;
		this.readyState = 0;
		this._fire('abort');
	}
	_state(n) {
		this.readyState = n;
		this._fire('readystatechange');
	}
	_fire(type, init) {
		const ev = type === 'readystatechange' ? new Event(type) :
			new ProgressEvent(type, init);
		const h = this['on' + type];
		ev.target = ev.currentTarget = this;
		if (typeof h === 'function')
			try {
				h.call(this, ev);
			} catch (e) {
				report(e);
			}
		const m = this[LISTENERS];
		if (m && m[type])
			for (const l of m[type].slice())
				try {
					l.fn.call(this, ev);
				} catch (e) {
					report(e);
				}
	}
	send(body) {
		const run = () => {
			if (this._aborted)
				return;
			const b = this._method === 'GET' || this._method === 'HEAD' ?
				null : bodyString(body);
			const type = b !== null && bodyType(body);
			if (type && !this._headers.has('content-type'))
				this._headers.set('content-type', type);
			const args = [this._method, this._url, this._headers, b,
				this.withCredentials ? 'include' : 'same-origin'];
			if (/^(data|blob):/i.test(this._url)) {
				const d = localURL(this._url);
				done(d && { status: 200, url: this._url, body: d.body,
					headers: 'content-type: ' + d.type + '\r\n' });
				return;
			}
			/* Route async XHR through the controlling ServiceWorker (e.g., hls.js
			 * loading Telegram hls/, hls_quality_file/, hls_stream/ playlists & chunks) */
			if (this._async && !api.worker && _swContainer &&
			    _swContainer._controller && _swContainer._controller._wid &&
			    /^(https?|file):/i.test(this._url)) {
				const init = {
					method: this._method,
					headers: this._headers,
					credentials: this.withCredentials ? 'include' : 'same-origin',
					mode: 'cors',
				};
				if (b !== null)
					init.body = b;
				const req = new Request(this._url, init);
				_swInterceptFetch(req, 30000).then((swRes) => {
					if (this._aborted)
						return;
					if (!swRes) {
						doRequestAsync(...args).then(done, () => done(null));
						return;
					}
					let hstr = '';
					swRes.headers.forEach((v, k) => { hstr += k + ': ' + v + '\r\n'; });
					swRes.arrayBuffer().then((ab) => {
						if (this._aborted)
							return;
						done({
							status: swRes.status || 200,
							url: swRes.url || this._url,
							headers: hstr,
							body: new Uint8Array(ab),
						});
					}, () => done(null));
				}, () => {
					if (!this._aborted)
						doRequestAsync(...args).then(done, () => done(null));
				});
				return;
			}
			/* asynchronous ones in the background: the page lives
			 * on while they wait */
			if (this._async)
				doRequestAsync(...args).then(done, () => done(null));
			else
				done(doRequest(...args));
		};
		const done = (r) => {
			if (this._aborted)
				return;
			if (!r) {
				this.status = 0;
				this._state(4);
				this._fire('error');
				this._fire('loadend');
				return;
			}
			this.status = r.status;
			this.statusText = STATUS_TEXT[r.status] || '';
			this.responseURL = r.url;
			this._resHeaders = parseHeaders(r.headers);
			this._raw = asBytes(r.body) || new Uint8Array(0);
			this._text = null;
			this._xml = undefined;
			const sz = this._raw.byteLength;
			const pinfo = { lengthComputable: true, loaded: sz, total: sz };
			this._state(2);
			this._state(3);
			if (sz > 0)
				this._fire('progress', pinfo);
			this._state(4);
			this._fire('load', pinfo);
			this._fire('loadend', pinfo);
		};
		this._fire('loadstart');
		if (this._async)
			addTimer(run, 0, [], false);
		else
			run();
	}
}
XMLHttpRequest.UNSENT = 0;
XMLHttpRequest.OPENED = 1;
XMLHttpRequest.HEADERS_RECEIVED = 2;
XMLHttpRequest.LOADING = 3;
XMLHttpRequest.DONE = 4;

class AbortSignal extends EventTarget {
	constructor() {
		super();
		this.aborted = false;
		this.reason = undefined;
		this.onabort = null;
	}
	throwIfAborted() {
		if (this.aborted)
			throw this.reason;
	}
	static abort(r) {
		const c = new AbortController();
		c.abort(r);
		return c.signal;
	}
	static timeout(ms) {
		const c = new AbortController();
		addTimer(() => c.abort(new DOMException('timeout',
			'TimeoutError')), ms, [], false);
		return c.signal;
	}
	static any(signals) {
		const c = new AbortController();
		for (const s of signals)
			s.addEventListener('abort', () => c.abort(s.reason));
		return c.signal;
	}
}
class AbortController {
	constructor() { this.signal = new AbortSignal(); }
	abort(reason) {
		const s = this.signal;
		if (s.aborted)
			return;
		s.aborted = true;
		s.reason = reason === undefined ?
			new DOMException('aborted', 'AbortError') : reason;
		const ev = new Event('abort');
		if (typeof s.onabort === 'function')
			s.onabort(ev);
		dispatch(s, ev);
	}
}

/*
 * Storage. localStorage is kept on disk by C (api.storage(): one file
 * per origin, read at the first use), saved half a second after a
 * change and when the page goes; sessionStorage lives with the page.
 */
const STORAGE_QUOTA = 5 << 20;	/* characters, keys and values */
/* a Storage's state, found from the object and from its proxy */
const stores = new WeakMap();
const disks = [];
function store(t) {
	const st = stores.get(t);
	if (!st.m) {
		st.m = new Map();
		let o = null;
		if (st.disk)
			try {
				o = JSON.parse(api.storage());
			} catch (e) {}
		if (o && typeof o === 'object')
			for (const k in o) {
				const v = String(o[k]);
				st.m.set(k, v);
				st.size += k.length + v.length;
			}
	}
	return st;
}
function storeFlush(st) {
	timers.delete(st.timer);
	st.timer = 0;
	api.storage(JSON.stringify(Object.fromEntries(st.m)));
}
function storeChanged(st) {
	if (st.disk && !st.timer)
		st.timer = addTimer(storeFlush, 500, [st], false);
}
api.storageFlush = function () {
	for (const st of disks)
		if (st.timer)
			storeFlush(st);
};
class Storage {
	constructor() {
		stores.set(this, { m: null, disk: false, size: 0, timer: 0 });
	}
	get length() { return store(this).m.size; }
	key(i) { return [...store(this).m.keys()][i] ?? null; }
	getItem(k) {
		const v = store(this).m.get(String(k));
		return v === undefined ? null : v;
	}
	setItem(k, v) {
		const st = store(this);
		k = String(k);
		v = String(v);
		const old = st.m.get(k);
		const size = st.size - (old === undefined ? 0 :
			k.length + old.length) + k.length + v.length;
		if (size > STORAGE_QUOTA)
			throw new DOMException('the storage is full',
				'QuotaExceededError');
		st.size = size;
		if (old === v)
			return;
		st.m.set(k, v);
		storeChanged(st);
		if (st.disk && api.storageNotify)
			api.storageNotify(k, old === undefined ? null : old, v, href);
	}
	removeItem(k) {
		const st = store(this), v = st.m.get(k = String(k));
		if (v === undefined)
			return;
		st.size -= k.length + v.length;
		st.m.delete(k);
		storeChanged(st);
		if (st.disk && api.storageNotify)
			api.storageNotify(k, v, null, href);
	}
	clear() {
		const st = store(this);
		if (!st.m.size)
			return;
		st.m.clear();
		st.size = 0;
		storeChanged(st);
		if (st.disk && api.storageNotify)
			api.storageNotify(null, null, null, href);
	}
}
api.stEvent = function (key, oldValue, newValue, url) {
	if (api.worker)
		return;
	const area = globals.localStorage;
	const st = stores.get(area);
	if (st && st.m) {
		if (key === null) {
			st.m.clear();
			st.size = 0;
		} else {
			const cur = st.m.get(key);
			if (newValue === null) {
				if (cur !== undefined) {
					st.size = Math.max(0, st.size - (key.length + cur.length));
					st.m.delete(key);
				}
			} else {
				const prevLen = cur === undefined ? 0 : key.length + cur.length;
				st.size = Math.max(0, st.size - prevLen) + key.length + newValue.length;
				st.m.set(key, newValue);
			}
		}
	}
	dispatch(g, new StorageEvent('storage', {
		key, oldValue, newValue, url: url || '', storageArea: area,
	}));
};
function newStorage(disk) {
	const t = new Storage(), p = new Proxy(t, storageHandler);
	const st = stores.get(t);
	st.disk = disk;
	stores.set(p, st);
	if (disk)
		disks.push(st);
	return p;
}
const storageHandler = {
	get(t, p, r) {
		if (typeof p !== 'string' || p in t)
			return Reflect.get(t, p, r);
		return t.getItem(p) ?? undefined;
	},
	set(t, p, v) {
		t.setItem(p, v);
		return true;
	},
	deleteProperty(t, p) {
		t.removeItem(p);
		return true;
	},
	/* the keys as own properties: Object.keys(), for...in, in */
	has(t, p) {
		return p in t || typeof p === 'string' && t.getItem(p) !== null;
	},
	ownKeys(t) {
		return [...store(t).m.keys()];
	},
	getOwnPropertyDescriptor(t, p) {
		const v = typeof p === 'string' ? t.getItem(p) : null;
		return v === null ? undefined : { value: v, writable: true,
			enumerable: true, configurable: true };
	},
};

/* Observers: no layout notifications; intersection observers say
 * "visible" once, which is what lazy loaders wait for. */
/*
 * MutationObserver: records made around the natives that change the
 * tree (insert, remove, attributes, text), delivered in a microtask.
 * Nothing is looked at while no observer observes.
 */
class MutationRecord {
	constructor(type, target, o = {}) {
		this.type = type;
		this.target = target;
		this.addedNodes = list(o.added || []);
		this.removedNodes = list(o.removed || []);
		this.previousSibling = o.prev || null;
		this.nextSibling = o.next || null;
		this.attributeName = o.name === undefined ? null : o.name;
		this.attributeNamespace = null;
		this.oldValue = o.old === undefined ? null : o.old;
	}
}

/* A node holds its registrations ([{ observer, options }]), an observer
 * its nodes weakly: a tree dropped goes with its observers. Kept the
 * other way (a WeakMap of nodes, a set of them in the observer, the
 * value holding the key), no tree a MutationObserver watched was ever
 * freed: YouTube's components, one copy a video. */
const MO_REGS = Symbol('registrations');
let nobserving = 0;			/* registrations, all nodes */
const pendingObservers = new Set();

function observedMutation(type, target, o) {
	const seen = new Set();
	for (let n = target; n; n = api.parent(n)) {
		const regs = n[MO_REGS];
		if (!regs)
			continue;
		for (const { observer, options: op } of regs) {
			if (seen.has(observer) || (n !== target && !op.subtree))
				continue;
			if (type === 'childList' ? !op.childList :
			    type === 'attributes' ? !op.attributes ||
			    (op.attributeFilter && !op.attributeFilter.includes(
				o.name)) : !op.characterData)
				continue;
			seen.add(observer);
			const keep = type === 'attributes' ? op.attributeOldValue :
				type === 'characterData' ? op.characterDataOldValue :
				false;
			observer._records.push(new MutationRecord(type, target,
				keep ? o : Object.assign({}, o, { old: undefined })));
			if (!pendingObservers.size)
				queueMicrotask(notifyObservers);
			pendingObservers.add(observer);
		}
	}
}

function notifyObservers() {
	const all = [...pendingObservers];
	pendingObservers.clear();
	for (const ob of all) {
		const r = ob.takeRecords();
		if (r.length)
			try {
				ob._cb.call(ob, r, ob);
			} catch (e) {
				report(e);
			}
	}
}

class MutationObserver {
	constructor(cb) {
		if (typeof cb !== 'function')
			throw new TypeError('MutationObserver: not a function');
		this._cb = cb;
		this._records = [];
		this._nodes = [];	/* WeakRefs */
	}
	observe(target, options = {}) {
		check(target);
		const op = Object.assign({}, options);
		if (op.attributeOldValue || op.attributeFilter)
			op.attributes = op.attributes !== false;
		if (op.characterDataOldValue)
			op.characterData = op.characterData !== false;
		if (!op.childList && !op.attributes && !op.characterData)
			throw new TypeError('MutationObserver: nothing to observe');
		if (op.attributeFilter)
			op.attributeFilter = Array.from(op.attributeFilter, String);
		let regs = target[MO_REGS];
		if (!regs)
			target[MO_REGS] = regs = [];
		const r = regs.find((x) => x.observer === this);
		if (r) {
			r.options = op;
		} else {
			regs.push({ observer: this, options: op });
			nobserving++;
			this._nodes = this._nodes.filter((w) => w.deref());
			this._nodes.push(new WeakRef(target));
		}
	}
	disconnect() {
		for (const w of this._nodes) {
			const n = w.deref();
			const regs = n && n[MO_REGS] || [];
			const i = regs.findIndex((x) => x.observer === this);
			if (i >= 0) {
				regs.splice(i, 1);
				nobserving--;
			}
		}
		this._nodes = [];
		this._records = [];
	}
	takeRecords() {
		const r = this._records;
		this._records = [];
		return r;
	}
}

{
	const setAttr = api.setAttr, removeAttr = api.removeAttr;
	const setData = api.setData, insertNode = api.insert;
	const remove = api.remove;

	api.setAttr = function (el, name, v) {
		if (nobserving)
			observedMutation('attributes', el, { name,
				old: api.getAttr(el, name) });
		return setAttr(el, name, v);
	};
	api.removeAttr = function (el, name) {
		if (nobserving && api.getAttr(el, name) !== null)
			observedMutation('attributes', el, { name,
				old: api.getAttr(el, name) });
		return removeAttr(el, name);
	};
	api.setData = function (n, v) {
		if (nobserving)
			observedMutation('characterData', n, { old: api.data(n) });
		return setData(n, v);
	};
	api.remove = function (n) {
		const p = nobserving && api.parent(n);
		if (p)
			observedMutation('childList', p, { removed: [n],
				prev: api.prev(n), next: api.next(n) });
		return remove(n);
	};
	api.insert = function (parent, node, ref) {
		if (!nobserving)
			return insertNode(parent, node, ref);
		const frag = api.type(node) === S_FRAG;
		const added = frag ? api.children(node, false) : [node];
		const old = !frag && api.parent(node);
		if (old)
			observedMutation('childList', old, { removed: [node],
				prev: api.prev(node), next: api.next(node) });
		const prev = ref ? api.prev(ref) : api.last(parent);
		const r = insertNode(parent, node, ref);
		if (r && added.length)
			observedMutation('childList', parent, { added, prev,
				next: ref || null });
		return r;
	};
}
/*
 * slotchange (DOM 4.2.2.5): the slots of a host whose children or
 * slots changed are looked at in a microtask, once for all the
 * changes of a task; a slot whose assigned nodes are not those of the
 * last look gets the event, a slot showing its fallback when that
 * changes. Only once a shadow root was wrapped: before, no script can
 * listen to a slot.
 */
let shadowSeen = false;
const slotHosts = new Set();	/* hosts to look at */
const slotsForced = new Set();	/* slots whose fallback changed */
const slotsShown = new WeakMap();	/* host: Map of slot: its nodes */
function slotsTouched(host, slot) {
	if (!slotHosts.size && !slotsForced.size)
		THEN.call(RESOLVED, slotsCheck);
	if (slot)
		slotsForced.add(slot);
	else
		slotHosts.add(host);
}
/* What the slots of host h's tree show now */
function slotsNow(h) {
	const r = api.shadow(h), now = new Map();
	for (const s of r ? query(r, 'slot', 0) : []) {
		const a = assigned(s, false, false);
		if (a.length)
			now.set(s, a);
	}
	return now;
}
/* h (a host, or the host of the tree of a node) is about to change:
 * the first time, what its slots showed before, else a root made
 * before any was wrapped (the parser's) had every slot fire */
function slotsBefore(h) {
	if (h && api.shadow(h) && !slotsShown.has(h))
		slotsShown.set(h, slotsNow(h));
}
function slotsCheck() {
	const hosts = [...slotHosts], fired = new Set();
	slotHosts.clear();
	for (const h of hosts) {
		const was = slotsShown.get(h) || new Map(), now = slotsNow(h);
		for (const s of new Set([...now.keys(), ...was.keys()])) {
			const a = now.get(s) || [], b = was.get(s) || [];
			if (a.length !== b.length ||
			    a.some((n, i) => n !== b[i]))
				fired.add(s);
		}
		slotsShown.set(h, now);
	}
	for (const s of slotsForced)
		fired.add(s);
	slotsForced.clear();
	for (const s of fired)
		dispatch(s, new Event('slotchange', { bubbles: true }));
}
{
	const insertNode = api.insert, remove = api.remove;
	const setAttr = api.setAttr, removeAttr = api.removeAttr;
	const hasSlot = (n) => {
		const t = api.type(n);
		return (t === S_EL && api.name(n) === 'slot') ||
			((t === S_EL || t === S_FRAG) && api.first(n) &&
			 query(n, 'slot', 1).length > 0);
	};
	/* before a node (with a slot in it: slot) comes into p or leaves
	 * it, after */
	const before = (p, slot) => {
		if (!p)
			return;
		slotsBefore(p);
		const r = slot && rootOf(p);
		if (r instanceof ShadowRoot)
			slotsBefore(api.host(r));
	};
	const touch = (p, slot) => {
		if (!p)
			return;
		if (api.shadow(p))
			slotsTouched(p);
		const r = rootOf(p);
		if (!(r instanceof ShadowRoot))
			return;
		if (slot)
			slotsTouched(api.host(r));
		else if (p instanceof SLOT && !assigned(p, false, false).length)
			slotsTouched(null, p);
	};

	api.insert = function (parent, node, ref) {
		if (!shadowSeen)
			return insertNode(parent, node, ref);
		const slot = hasSlot(node), old = api.parent(node);
		before(old, slot);
		before(parent, slot);
		touch(old, slot);
		const r = insertNode(parent, node, ref);
		touch(parent, slot);
		return r;
	};
	api.remove = function (n) {
		if (shadowSeen) {
			const p = api.parent(n), slot = hasSlot(n);
			before(p, slot);
			touch(p, slot);
		}
		return remove(n);
	};
	/* the host whose slots an attribute name of el changes */
	const hostOf = (el, name) => {
		const p = name === 'slot' && api.parent(el), r = name ===
			'name' && el instanceof SLOT && rootOf(el);
		return p && api.shadow(p) ? p : r instanceof ShadowRoot ?
			api.host(r) : null;
	};
	const attr = (el, name) => {
		const p = name === 'slot' && api.parent(el);
		if (p && api.shadow(p))
			slotsTouched(p);
		else if (name === 'name' && el instanceof SLOT)
			touch(el, true);
	};
	api.setAttr = function (el, name, v) {
		if (shadowSeen)
			slotsBefore(hostOf(el, name));
		const r = setAttr(el, name, v);
		if (shadowSeen)
			attr(el, name);
		return r;
	};
	api.removeAttr = function (el, name) {
		if (shadowSeen)
			slotsBefore(hostOf(el, name));
		const r = removeAttr(el, name);
		if (shadowSeen)
			attr(el, name);
		return r;
	};
}

/*
 * IntersectionObserver: targets against the viewport (or a root), grown
 * by rootMargin; an entry at observe() and whenever a target crosses a
 * threshold, in the rendering step (api.frame()).
 */
const intersectionObservers = new Set();

/*
 * Observers are held by the page while one of their targets is in the
 * document. With all their targets out, only by those targets (a node
 * holds its observers) and by scripts: they rest, a weak reference
 * here, their targets weak in them, and wake when a target is back.
 * Held for good, they kept every component YouTube dropped, their
 * callbacks closing over it.
 */
const OBSERVERS = Symbol('observers');
const resting = new Set();	/* WeakRefs of observers whose targets are out */

function observedBy(el, o, on) {
	let s = el[OBSERVERS];
	if (on) {
		if (!s)
			el[OBSERVERS] = s = new Set();
		s.add(o);
	} else if (s) {
		s.delete(o);
	}
}

/* After a check: targets out of the document, already told so, rest
 * weakly; the observer too when none is left in */
function rest(o, active) {
	for (const [el, last] of o._targets)
		if (!el.isConnected && last !== undefined && o._out(last)) {
			o._targets.delete(el);
			o._away.push([new WeakRef(el), last]);
		}
	if (!o._targets.size && active.has(o)) {
		active.delete(o);
		if (o._away.length)
			resting.add(new WeakRef(o));
	}
}

/* Resting observers with a target back in the document: active again */
function wake() {
	for (const r of [...resting]) {
		const o = r.deref();
		let back = false;
		if (o)
			o._away = o._away.filter(([w, last]) => {
				const el = w.deref();
				if (!el)
					return false;
				if (!el.isConnected)
					return true;
				o._targets.set(el, last);
				back = true;
				return false;
			});
		if (!o || back || !o._away.length)
			resting.delete(r);
		if (o && back)
			o._active.add(o);
	}
}

/* An observer's targets: observe, unobserve, disconnect */
function watch(o, el) {
	check(el);
	o._away = o._away.filter(([w]) => w.deref() !== el);
	observedBy(el, o, true);
	if (o._targets.has(el))
		return;
	o._targets.set(el, undefined);
	o._active.add(o);
	observersNew = true;
}
function unwatch(o, el) {
	o._targets.delete(el);
	o._away = o._away.filter(([w]) => w.deref() !== el);
	observedBy(el, o, false);
	if (!o._targets.size)
		o._active.delete(o);
}
function unwatchAll(o) {
	for (const el of o._targets.keys())
		observedBy(el, o, false);
	for (const [w] of o._away) {
		const el = w.deref();
		if (el)
			observedBy(el, o, false);
	}
	o._targets.clear();
	o._away = [];
	o._active.delete(o);
}

/* Entries with their fields on the prototype, as browsers have them:
 * the intersection-observer polyfill (YouTube loads it) replaces an
 * IntersectionObserver whose entries lack intersectionRatio there */
const ENTRY = Symbol('entry');
class IntersectionObserverEntry {
	constructor(init) { this[ENTRY] = init; }
}
class ResizeObserverEntry {
	constructor(init) { this[ENTRY] = init; }
}
for (const [cls, names] of [[IntersectionObserverEntry, ['target', 'time',
    'isIntersecting', 'intersectionRatio', 'isVisible', 'boundingClientRect',
    'intersectionRect', 'rootBounds']], [ResizeObserverEntry, ['target',
    'contentRect', 'borderBoxSize', 'contentBoxSize',
    'devicePixelContentBoxSize']]])
	for (const n of names)
		Object.defineProperty(cls.prototype, n, { configurable: true,
			enumerable: true, get() { return this[ENTRY][n]; } });
let ioLast = '';

function margins(s, w, h) {
	const p = String(s || '0px').trim().split(/\s+/).map((v, i) => {
		const n = parseFloat(v) || 0;
		return /%$/.test(v) ? n / 100 * (i % 2 ? w : h) : n;
	});
	const [t = 0, r = t, b = t, l = r] = p;
	return [t, r, b, l];
}

/*
 * The rendering step of HTML's event loop, after the timers and their
 * microtasks, at most every 16 ms: animation frame callbacks, then
 * resize observers (again while sizes move, 4 rounds at most), then
 * intersection observers. Observers look only when the page scrolled
 * or changed, or a target is new. api.frame() returns ms until the
 * next step is due, -1 when nothing waits for one.
 */
const frameCallbacks = new Map();
const FRAME = 1000 / 60;
let frameIds = 0, lastFrame = -1e9, observersNew = false;

function frameWanted() {
	if (frameCallbacks.size || observersNew)
		return true;
	if (!intersectionObservers.size && !resizeObservers.size &&
	    !resting.size)
		return false;
	return api.viewport().join() + ',' + api.gen() !== ioLast;
}

api.frame = function () {
	const now = api.now();
	if (pageHidden)
		return -1;	/* asked again when it shows */
	if (!frameWanted())
		return frameCallbacks.size || intersectionObservers.size ||
			resizeObservers.size || resting.size ? 100 : -1;
	/* frames on a steady 60 Hz grid, not 16 ms after the last one:
	 * a game stepping at 60 Hz then gets one step per frame */
	if (now - lastFrame < FRAME - 1)
		return FRAME - (now - lastFrame);
	lastFrame = now - lastFrame < 2 * FRAME ? lastFrame + FRAME : now;
	const cbs = [...frameCallbacks.values()];
	frameCallbacks.clear();
	for (const fn of cbs) {
		try {
			fn(Math.min(lastFrame, now) - start);	/* performance.now() */
		} catch (e) {
			report(e);
		}
		api.drain();	/* each callback, its microtasks */
	}
	observersNew = false;
	wake();
	for (let round = 0; round < 4; round++) {
		let moved = false;
		for (const ro of [...resizeObservers])
			moved = ro._check() || moved;
		if (!moved)
			break;
	}
	for (const ro of [...resizeObservers])
		rest(ro, resizeObservers);
	const v = api.viewport();
	for (const io of [...intersectionObservers]) {
		io._check(v);
		rest(io, intersectionObservers);
	}
	ioLast = v.join() + ',' + api.gen();
	return frameWanted() ? 16 : intersectionObservers.size ||
		resizeObservers.size || resting.size ? 100 : -1;
};

class IntersectionObserver {
	constructor(cb, opts = {}) {
		if (typeof cb !== 'function')
			throw new TypeError('IntersectionObserver: not a function');
		this._cb = cb;
		this.root = opts.root || null;
		this.rootMargin = opts.rootMargin || '0px';
		const t = [].concat(opts.threshold === undefined ? 0 :
			opts.threshold).map(Number).sort((a, b) => a - b);
		this.thresholds = t.length ? t : [0];
		this.delay = opts.delay || 0;
		this.trackVisibility = !!opts.trackVisibility;
		this._targets = new Map();	/* element: last threshold index */
		this._away = [];		/* [WeakRef, last] of those out */
		this._active = intersectionObservers;
	}
	observe(el) { watch(this, el); }
	unobserve(el) { unwatch(this, el); }
	disconnect() { unwatchAll(this); }
	_out(last) { return last === -1; }
	takeRecords() { return []; }
	_check(v) {
		const root = this.root && this.root !== document ?
			this.root.getBoundingClientRect() :
			new DOMRect(0, 0, v[0], v[1]);
		const [mt, mr, mb, ml] = margins(this.rootMargin, root.width,
			root.height);
		const rx0 = root.left - ml, ry0 = root.top - mt;
		const rx1 = root.right + mr, ry1 = root.bottom + mb;
		const entries = [];
		for (const [el, last] of this._targets) {
			const b = el.isConnected ? el.getBoundingClientRect() :
				new DOMRect();
			let cx0 = rx0, cy0 = ry0, cx1 = rx1, cy1 = ry1;
			if (el.isConnected) {
				for (let a = el.parentElement; a && a !== this.root &&
				     a !== document.body && a !== document.documentElement;
				     a = a.parentElement) {
					if (!api.scrollInfo(a)) continue;
					const ar = a.getBoundingClientRect();
					if (ar.left > cx0) cx0 = ar.left;
					if (ar.top > cy0) cy0 = ar.top;
					if (ar.right < cx1) cx1 = ar.right;
					if (ar.bottom < cy1) cy1 = ar.bottom;
				}
			}
			const x0 = Math.max(b.left, cx0), y0 = Math.max(b.top, cy0);
			const x1 = Math.min(b.right, cx1), y1 = Math.min(b.bottom, cy1);
			const meets = el.isConnected && x0 <= x1 && y0 <= y1 &&
				(b.width > 0 || b.height > 0 || x0 < x1 || y0 < y1);
			const area = b.width * b.height;
			const ratio = !meets ? 0 : area > 0 ?
				Math.max(0, x1 - x0) * Math.max(0, y1 - y0) / area : 1;
			let idx = meets ? 0 : -1;
			if (meets)
				for (const t of this.thresholds)
					if (ratio >= t)
						idx++;
			if (idx === last)
				continue;
			this._targets.set(el, idx);
			const inter = meets ? new DOMRect(x0, y0, x1 - x0, y1 - y0) :
				new DOMRect();
			entries.push(new IntersectionObserverEntry({ target: el,
				time: performance.now(), isIntersecting: meets,
				intersectionRatio: ratio, isVisible: meets,
				boundingClientRect: b, intersectionRect: inter,
				rootBounds: new DOMRect(rx0, ry0, rx1 - rx0, ry1 - ry0) }));
		}
		if (entries.length) {
			try {
				this._cb.call(this, entries, this);
			} catch (e) {
				report(e);
			}
			api.drain();
		}
	}
}
/* ResizeObserver: an entry at observe() and when a target's size
 * changes, looked at with the intersection observers */
const resizeObservers = new Set();

class ResizeObserver {
	constructor(cb) {
		if (typeof cb !== 'function')
			throw new TypeError('ResizeObserver: not a function');
		this._cb = cb;
		this._targets = new Map();	/* element: last "w h" */
		this._away = [];		/* [WeakRef, last] of those out */
		this._active = resizeObservers;
	}
	observe(el) { watch(this, el); }
	unobserve(el) { unwatch(this, el); }
	disconnect() { unwatchAll(this); }
	_out(last) { return last === '0 0'; }
	takeRecords() { return []; }
	_check() {
		const entries = [];
		for (const [el, last] of this._targets) {
			const r = el.isConnected ? el.getBoundingClientRect() :
				new DOMRect();
			const key = r.width + ' ' + r.height;
			if (key === last)
				continue;
			this._targets.set(el, key);
			const size = [{ inlineSize: r.width, blockSize: r.height }];
			entries.push(new ResizeObserverEntry({ target: el,
				contentRect: new DOMRect(0, 0, r.width, r.height),
				borderBoxSize: size, contentBoxSize: size,
				devicePixelContentBoxSize: size }));
		}
		if (entries.length) {
			try {
				this._cb.call(this, entries, this);
			} catch (e) {
				report(e);
			}
			api.drain();
		}
		return entries.length > 0;
	}
}
class PerformanceObserver {
	observe() {}
	disconnect() {}
	takeRecords() { return []; }
}
PerformanceObserver.supportedEntryTypes = [];

/* The window */

class Window extends EventTarget {}
class Navigator {}
class Screen {}
class Location {}
class History {}
Object.setPrototypeOf(location, Location.prototype);
Object.setPrototypeOf(history, History.prototype);

class ClipboardItem {
	constructor(items = {}, opts = {}) {
		this._items = Object.assign(Object.create(null), items);
		this.types = Object.freeze(Object.keys(this._items));
		this.presentationStyle = opts.presentationStyle || 'unspecified';
	}
	getType(type) {
		const v = this._items[type];
		if (!v) return Promise.reject(new DOMException('Type not found', 'NotFoundError'));
		return Promise.resolve(v).then((x) => x instanceof Blob ? x : new Blob([String(x)], { type }));
	}
}
class MediaMetadata {
	constructor(init = {}) {
		this.title = init.title != null ? String(init.title) : '';
		this.artist = init.artist != null ? String(init.artist) : '';
		this.album = init.album != null ? String(init.album) : '';
		this.artwork = Array.isArray(init.artwork) ? init.artwork.map((a) => Object.assign({}, a)) : [];
	}
}
class MediaSession {
	constructor() {
		this._meta = null;
		this._state = 'none';
		this._handlers = new Map();
		this._pos = null;
	}
	get metadata() { return this._meta; }
	set metadata(v) { this._meta = v || null; }
	get playbackState() { return this._state; }
	set playbackState(v) {
		if (v === 'none' || v === 'paused' || v === 'playing') this._state = v;
	}
	setActionHandler(action, fn) {
		if (fn == null) this._handlers.delete(String(action));
		else if (typeof fn === 'function') this._handlers.set(String(action), fn);
	}
	setPositionState(st) {
		if (!st) { this._pos = null; return; }
		if (st.duration != null && (st.duration < 0 || Number.isNaN(st.duration)))
			throw new TypeError('Invalid duration');
		this._pos = Object.assign({}, st);
	}
	setMicrophoneActive() {}
	setCameraActive() {}
}
class EventSource extends EventTarget {
	constructor(url, init = {}) {
		super();
		if (arguments.length < 1)
			throw new TypeError("Failed to construct 'EventSource': 1 argument required.");
		this.url = new URL(String(url), href).href;
		this.withCredentials = !!(init && init.withCredentials);
		this.readyState = 0;
		this.onopen = null;
		this.onmessage = null;
		this.onerror = null;
		this._lastId = '';
		this._retry = 3000;
		this._timer = 0;
		this._closed = false;
		this._connect();
	}
	_fire(type, ev) {
		const h = this['on' + type];
		if (typeof h === 'function') {
			try { h.call(this, ev); } catch (e) { report(e); }
		}
		this.dispatchEvent(ev);
	}
	_parse(text) {
		if (!text) return;
		if (text.charCodeAt(0) === 0xFEFF) text = text.slice(1);
		const lines = text.split(/\r\n|\r|\n/);
		let evType = '', data = [], hasId = false, curId = this._lastId;
		const flush = () => {
			if (hasId) this._lastId = curId;
			if (!data.length) { evType = ''; hasId = false; return; }
			const type = evType || 'message';
			const payload = data.join('\n');
			evType = ''; data = []; hasId = false;
			if (this._closed) return;
			const me = new MessageEvent(type, {
				data: payload,
				origin: new URL(this.url).origin,
				lastEventId: this._lastId,
			});
			this._fire(type, me);
		};
		for (const line of lines) {
			if (line === '') { flush(); continue; }
			if (line[0] === ':') continue;
			const c = line.indexOf(':');
			const field = c < 0 ? line : line.slice(0, c);
			let val = c < 0 ? '' : line.slice(c + 1);
			if (val[0] === ' ') val = val.slice(1);
			if (field === 'event') evType = val;
			else if (field === 'data') data.push(val);
			else if (field === 'id' && val.indexOf('\0') < 0) { curId = val; hasId = true; }
			else if (field === 'retry' && /^\d+$/.test(val)) this._retry = Math.max(100, parseInt(val, 10));
		}
	}
	_connect() {
		if (this._closed) return;
		this.readyState = 0;
		const hdrs = new Headers({ 'Accept': 'text/event-stream', 'Cache-Control': 'no-cache' });
		if (this._lastId) hdrs.set('Last-Event-ID', this._lastId);
		doRequestAsync('GET', this.url, hdrs, null, this.withCredentials ? 'include' : 'same-origin', 'cors')
			.then((r) => {
				if (this._closed) return;
				if (!r || r.opaque || r.status !== 200) {
					this._fail(r && (r.status === 204 || (r.status >= 400 && r.status < 500)));
					return;
				}
				const rh = parseHeaders(r.headers);
				const ct = (rh.get('content-type') || '').toLowerCase();
				if (!ct.startsWith('text/event-stream')) {
					this._fail(true);
					return;
				}
				this.readyState = 1;
				this._fire('open', new Event('open'));
				this._parse(bodyText(r.body || ''));
				if (!this._closed) this._fail(false);
			}, () => {
				if (!this._closed) this._fail(false);
			});
	}
	_fail(fatal) {
		if (this._closed) return;
		if (fatal) {
			this.readyState = 2;
			this._closed = true;
			this._fire('error', new Event('error'));
			return;
		}
		this.readyState = 0;
		this._fire('error', new Event('error'));
		if (!this._closed)
			this._timer = addTimer(() => { this._timer = 0; this._connect(); }, this._retry, [], false);
	}
	close() {
		this._closed = true;
		this.readyState = 2;
		if (this._timer) { clearTimer(this._timer); this._timer = 0; }
	}
}
EventSource.CONNECTING = EventSource.prototype.CONNECTING = 0;
EventSource.OPEN = EventSource.prototype.OPEN = 1;
EventSource.CLOSED = EventSource.prototype.CLOSED = 2;

const _mediaSession = new MediaSession();
const _clipboard = {
	writeText(text) {
		try {
			if (api.clipWrite) api.clipWrite(String(text == null ? '' : text));
			return Promise.resolve();
		} catch (e) {
			return Promise.reject(e);
		}
	},
	readText() {
		try {
			return Promise.resolve(api.clipRead ? String(api.clipRead()) : '');
		} catch (e) {
			return Promise.reject(e);
		}
	},
	write(items) {
		if (!Array.isArray(items) || !items.length) return Promise.resolve();
		const it = items[0];
		if (it && typeof it.getType === 'function' && it.types && it.types.includes('text/plain')) {
			return it.getType('text/plain').then((b) => b.text()).then((t) => _clipboard.writeText(t));
		}
		return Promise.resolve();
	},
	read() {
		return _clipboard.readText().then((t) => t ? [new ClipboardItem({ 'text/plain': new Blob([t], { type: 'text/plain' }) })] : []);
	},
};

const navigator = Object.create(Navigator.prototype, {
	userAgent: { value: api.ua || 'Mozilla/5.0 (X11; Linux x86_64; rv:128.0) Gecko/20100101 Firefox/128.0',
		enumerable: true },
	appName: { value: 'Netscape', enumerable: true },
	appCodeName: { value: 'Mozilla', enumerable: true },
	appVersion: { value: '5.0 (X11)', enumerable: true },
	product: { value: 'Gecko', enumerable: true },
	vendor: { value: '', enumerable: true },
	platform: { value: api.platform || 'Linux x86_64', enumerable: true },
	language: { value: 'en-US', enumerable: true },
	languages: { value: Object.freeze(['en-US', 'en']), enumerable: true },
	cookieEnabled: { value: true, enumerable: true },
	onLine: { value: true, enumerable: true },
	doNotTrack: { value: '1', enumerable: true },
	hardwareConcurrency: { value: api.cpus || 2, enumerable: true },
	maxTouchPoints: { value: api.touchPoints != null ? api.touchPoints : 0, enumerable: true },
	webdriver: { value: false, enumerable: true },
	pdfViewerEnabled: { value: false, enumerable: true },
	plugins: { value: list([]), enumerable: true },
	mimeTypes: { value: list([]), enumerable: true },
	/* methods may be replaced, as browsers' (sendBeacon wrappers) */
	javaEnabled: { value: () => false, writable: true, configurable: true },
	sendBeacon: { value: () => true, writable: true, configurable: true },
	vibrate: { value: () => false, writable: true, configurable: true },
	registerProtocolHandler: { value: () => {}, writable: true,
		configurable: true },
	clipboard: { value: _clipboard, enumerable: true },
	mediaSession: { value: _mediaSession, enumerable: true },
	serviceWorker: { get: () => _swContainer, enumerable: true },
	storage: { value: {
		estimate: () => Promise.resolve(api.storageEstimate ? api.storageEstimate() : { usage: 0, quota: 536870912 }),
		persisted: () => Promise.resolve(true),
		persist: () => Promise.resolve(true),
	}, enumerable: true },
	mediaCapabilities: { value: {
		/* what MediaSource takes plays well: the media extension
		 * refuses what a small machine does not */
		decodingInfo(c = {}) {
			const ok = (m, v) => !m || api.mseSupported(String(m.contentType) +
				(v && m.width ? '; width=' + m.width + '; height=' +
				m.height : '') + (v && m.framerate ? '; framerate=' +
				m.framerate : ''));
			const yes = (!!c.video || !!c.audio) && ok(c.video, 1) &&
				ok(c.audio, 0);
			return Promise.resolve({ supported: yes, smooth: yes,
				powerEfficient: yes, configuration: c });
		},
		encodingInfo: (c) => Promise.resolve({ supported: false,
			smooth: false, powerEfficient: false, configuration: c }),
	}, enumerable: true },
});
const screen = Object.create(Screen.prototype, {
	width: { get: () => api.viewport()[0], enumerable: true },
	height: { get: () => api.viewport()[1], enumerable: true },
	availWidth: { get: () => api.viewport()[0], enumerable: true },
	availHeight: { get: () => api.viewport()[1], enumerable: true },
	colorDepth: { value: 24, enumerable: true },
	pixelDepth: { value: 24, enumerable: true },
	orientation: { value: { type: 'landscape-primary', angle: 0,
		addEventListener() {} } },
});

const performance = {
	now: () => api.now() - start,
	timeOrigin: Date.now() - (api.now() - start),
	timing: { navigationStart: Date.now() },
	navigation: { type: 0, redirectCount: 0, TYPE_NAVIGATE: 0,
		TYPE_RELOAD: 1, TYPE_BACK_FORWARD: 2, TYPE_RESERVED: 255 },
	mark() {},
	measure() {},
	clearMarks() {},
	clearMeasures() {},
	getEntries: () => [],
	getEntriesByType: () => [],
	getEntriesByName: () => [],
	toJSON() { return {}; },
};

function fmt(args) {
	return args.map((a) => {
		if (typeof a === 'string')
			return a;
		if (a instanceof Error)
			return a + (a.stack ? '\n' + a.stack : '');
		if (a instanceof Node)
			return '[' + a.nodeName + ']';
		try {
			const s = JSON.stringify(a);
			return s === undefined ? String(a) : s;
		} catch (e) {
			return String(a);
		}
	}).join(' ');
}
const console = {};
for (const [k, level] of [['log', 0], ['info', 0], ['debug', 0],
	['trace', 0], ['dir', 0], ['table', 0], ['warn', 1], ['error', 2]])
	console[k] = (...a) => api.message(level, fmt(a));
console.assert = (c, ...a) => {
	if (!c)
		api.message(2, 'Assertion failed: ' + fmt(a));
};
for (const k of ['group', 'groupCollapsed', 'groupEnd', 'time', 'timeEnd',
	'timeLog', 'count', 'countReset', 'clear', 'profile', 'profileEnd',
	'timeStamp'])
	console[k] = () => {};

const crypto = {
	getRandomValues(a) {
		if (!ArrayBuffer.isView(a) || a instanceof Float32Array ||
		    a instanceof Float64Array)
			throw new DOMException('not an integer array',
				'TypeMismatchError');
		new Uint8Array(a.buffer, a.byteOffset, a.byteLength)
			.set(new Uint8Array(api.random(a.byteLength)));
		return a;
	},
	randomUUID() {
		const b = new Uint8Array(api.random(16));
		b[6] = (b[6] & 15) | 64;
		b[8] = (b[8] & 63) | 128;
		const h = [...b].map((x) => x.toString(16).padStart(2, '0'));
		return h.slice(0, 4).join('') + '-' + h.slice(4, 6).join('') +
			'-' + h.slice(6, 8).join('') + '-' +
			h.slice(8, 10).join('') + '-' + h.slice(10).join('');
	},
};

/*
 * crypto.subtle: digests (SHA-1, SHA-256, SHA-384, SHA-512), HMAC
 * (sign, verify) and PBKDF2 (deriveBits, deriveKey: ALTCHA's proof of
 * work), raw keys. No cipher: an AES key can be derived, imported and
 * exported, not used.
 */
const keys = new WeakMap();
class CryptoKey {
	constructor() {
		throw new TypeError('Illegal constructor');
	}
	get type() { return 'secret'; }
	get extractable() { return keys.get(this).extractable; }
	get algorithm() { return keys.get(this).algorithm; }
	get usages() { return keys.get(this).usages; }
}

function algName(a) {
	return String(a && typeof a === 'object' ? a.name : a).toUpperCase();
}

function cryptoError(what, name) {
	return new DOMException(what, name);
}

function hashOf(a) {
	const h = algName(a);
	if (!/^SHA-(1|256|384|512)$/.test(h))
		throw cryptoError(h + ' is not a supported hash',
			'NotSupportedError');
	return h;
}

function bytesOf(b, what) {
	const a = asBytes(b);
	if (!a)
		throw new TypeError(what + ': not a BufferSource');
	return a;
}

/* A secret key of algorithm alg (name, its parameters) on bytes */
function newKey(alg, bytes, extractable, usages) {
	const name = algName(alg);
	let algorithm, can;
	usages = [...usages].map(String);
	if (name === 'PBKDF2') {
		if (extractable)
			throw cryptoError('PBKDF2 keys are not extractable',
				'SyntaxError');
		algorithm = { name };
		can = ['deriveKey', 'deriveBits'];
	} else if (name === 'HMAC') {
		if (!alg.hash)
			throw new TypeError('HMAC: a hash is required');
		if (!bytes.length)
			throw cryptoError('empty HMAC key', 'DataError');
		algorithm = { name, hash: { name: hashOf(alg.hash) },
			length: bytes.length * 8 };
		can = ['sign', 'verify'];
	} else if (/^AES-(GCM|CBC|CTR|KW)$/.test(name)) {
		if (![16, 24, 32].includes(bytes.length))
			throw cryptoError('AES keys are 128, 192 or 256 bits',
				'DataError');
		algorithm = { name, length: bytes.length * 8 };
		can = name === 'AES-KW' ? ['wrapKey', 'unwrapKey'] :
			['encrypt', 'decrypt', 'wrapKey', 'unwrapKey'];
	} else {
		throw cryptoError(name + ' is not supported',
			'NotSupportedError');
	}
	if (!usages.length || usages.some((u) => !can.includes(u)))
		throw cryptoError('bad key usages for ' + name, 'SyntaxError');
	const k = Object.create(CryptoKey.prototype);
	keys.set(k, { extractable: !!extractable, algorithm,
		usages: [...new Set(usages)], bytes: bytes.slice() });
	return k;
}

/* key's record, if it is of algorithm name and allowed usage */
function keyFor(key, name, usage) {
	const k = keys.get(key);
	if (!k)
		throw new TypeError('not a CryptoKey');
	if (k.algorithm.name !== name || !k.usages.includes(usage))
		throw cryptoError('key not for ' + name + ' ' + usage,
			'InvalidAccessError');
	return k;
}

function pbkdf2Bits(alg, key, length, usage) {
	if (algName(alg) !== 'PBKDF2')
		throw cryptoError(algName(alg) + ' is not supported',
			'NotSupportedError');
	const k = keyFor(key, 'PBKDF2', usage);
	const iter = +alg.iterations;
	if (!length || length % 8 || !(iter >= 1))
		throw cryptoError('PBKDF2: bad length or iterations',
			'OperationError');
	const r = api.pbkdf2(hashOf(alg.hash), k.bytes,
		bytesOf(alg.salt, 'PBKDF2 salt'), iter, length / 8);
	if (!r)
		throw cryptoError('PBKDF2: cannot derive that', 'OperationError');
	return r;
}

/* each method answers a promise, its errors rejections */
const promised = (f) => function (...a) {
	try {
		return Promise.resolve(f(...a));
	} catch (e) {
		return Promise.reject(e);
	}
};

const subtle = {
	digest: promised((alg, data) => {
		const name = algName(alg);
		const r = api.digest(name, bytesOf(data, 'digest'));
		if (!r)
			throw cryptoError('digest: ' + name + ' is not supported',
				'NotSupportedError');
		return r;
	}),
	importKey: promised((format, data, alg, extractable, usages) => {
		if (format !== 'raw')
			throw cryptoError(format + ' keys are not supported',
				'NotSupportedError');
		return newKey(alg, bytesOf(data, 'importKey'), extractable,
			usages);
	}),
	exportKey: promised((format, key) => {
		const k = keys.get(key);
		if (!k)
			throw new TypeError('not a CryptoKey');
		if (format !== 'raw' || k.algorithm.name === 'PBKDF2')
			throw cryptoError(format + ' export is not supported',
				'NotSupportedError');
		if (!k.extractable)
			throw cryptoError('key not extractable',
				'InvalidAccessError');
		return bufferOf(k.bytes);
	}),
	sign: promised((alg, key, data) => {
		const k = keyFor(key, algName(alg), 'sign');
		if (k.algorithm.name !== 'HMAC')
			throw cryptoError('sign: not supported', 'NotSupportedError');
		return api.hmac(k.algorithm.hash.name, k.bytes,
			bytesOf(data, 'sign'));
	}),
	verify: promised((alg, key, sig, data) => {
		const k = keyFor(key, algName(alg), 'verify');
		if (k.algorithm.name !== 'HMAC')
			throw cryptoError('verify: not supported',
				'NotSupportedError');
		const a = new Uint8Array(api.hmac(k.algorithm.hash.name, k.bytes,
			bytesOf(data, 'verify')));
		const b = bytesOf(sig, 'verify');
		let d = a.length ^ b.length;
		for (let i = 0; i < a.length && i < b.length; i++)
			d |= a[i] ^ b[i];
		return d === 0;
	}),
	deriveBits: promised((alg, key, length) =>
		pbkdf2Bits(alg, key, length, 'deriveBits')),
	deriveKey: promised((alg, key, type, extractable, usages) => {
		const name = algName(type);
		let length = type && +type.length;
		if (name === 'HMAC' && !length)
			length = /^SHA-(384|512)$/.test(hashOf(type.hash)) ?
				1024 : 512;
		const r = pbkdf2Bits(alg, key, length, 'deriveKey');
		return newKey(type, new Uint8Array(r), extractable, usages);
	}),
};

/* Pure-JS AES-128/192/256 (FIPS-197) + WebCrypto AES-CTR / AES-CBC / AES-GCM */
const _aesXtime = (x) => ((x << 1) ^ ((x & 0x80) ? 0x1b : 0)) & 0xff;
const _aesExp = new Uint8Array(256);
const _aesLog = new Uint8Array(256);
const _aesSbox = new Uint8Array(256);
const _aesInvSbox = new Uint8Array(256);
const _aesRcon = new Uint8Array(11);
{
let p = 1;
for (let i = 0; i < 255; i++) {
_aesExp[i] = p;
_aesLog[p] = i;
p ^= _aesXtime(p);
}
_aesExp[255] = 1;
for (let x = 0; x < 256; x++) {
const q = x ? _aesExp[255 - _aesLog[x]] : 0;
const s = (q ^ ((q << 1) | (q >>> 7)) ^ ((q << 2) | (q >>> 6)) ^
((q << 3) | (q >>> 5)) ^ ((q << 4) | (q >>> 4)) ^ 0x63) & 0xff;
_aesSbox[x] = s;
_aesInvSbox[s] = x;
}
for (let i = 0, r = 1; i < 11; i++, r = _aesXtime(r))
_aesRcon[i] = r;
}
function _aesGmul(a, b) {
if (!a || !b) return 0;
let s = _aesLog[a] + _aesLog[b];
if (s >= 255) s -= 255;
return _aesExp[s];
}
function _aesExpand(key) {
const nk = key.length >> 2;
if (nk !== 4 && nk !== 6 && nk !== 8)
throw cryptoError('invalid AES key length', 'DataError');
const nr = nk + 6;
const rk = new Uint8Array(16 * (nr + 1));
rk.set(key);
for (let i = nk, total = 4 * (nr + 1); i < total; i++) {
let o = (i - 1) * 4;
let t0 = rk[o], t1 = rk[o + 1], t2 = rk[o + 2], t3 = rk[o + 3];
if (i % nk === 0) {
const tmp = t0;
t0 = _aesSbox[t1] ^ _aesRcon[(i / nk) - 1];
t1 = _aesSbox[t2];
t2 = _aesSbox[t3];
t3 = _aesSbox[tmp];
} else if (nk > 6 && i % nk === 4) {
t0 = _aesSbox[t0]; t1 = _aesSbox[t1];
t2 = _aesSbox[t2]; t3 = _aesSbox[t3];
}
const prev = (i - nk) * 4, cur = i * 4;
rk[cur] = rk[prev] ^ t0;
rk[cur + 1] = rk[prev + 1] ^ t1;
rk[cur + 2] = rk[prev + 2] ^ t2;
rk[cur + 3] = rk[prev + 3] ^ t3;
}
return { rk, nr };
}
function _aesEncBlock(rk, nr, inp, out) {
for (let i = 0; i < 16; i++) out[i] = inp[i] ^ rk[i];
for (let r = 1; r <= nr; r++) {
for (let i = 0; i < 16; i++) out[i] = _aesSbox[out[i]];
let t = out[1]; out[1] = out[5]; out[5] = out[9]; out[9] = out[13]; out[13] = t;
t = out[2]; out[2] = out[10]; out[10] = t;
t = out[6]; out[6] = out[14]; out[14] = t;
t = out[15]; out[15] = out[11]; out[11] = out[7]; out[7] = out[3]; out[3] = t;
if (r < nr) {
for (let c = 0; c < 16; c += 4) {
const a0 = out[c], a1 = out[c + 1], a2 = out[c + 2], a3 = out[c + 3];
const x = a0 ^ a1 ^ a2 ^ a3;
out[c] = a0 ^ x ^ _aesXtime(a0 ^ a1);
out[c + 1] = a1 ^ x ^ _aesXtime(a1 ^ a2);
out[c + 2] = a2 ^ x ^ _aesXtime(a2 ^ a3);
out[c + 3] = a3 ^ x ^ _aesXtime(a3 ^ a0);
}
}
const ro = r * 16;
for (let i = 0; i < 16; i++) out[i] ^= rk[ro + i];
}
return out;
}
function _aesDecBlock(rk, nr, inp, out) {
const r0 = nr * 16;
for (let i = 0; i < 16; i++) out[i] = inp[i] ^ rk[r0 + i];
for (let r = nr - 1; r >= 0; r--) {
let t = out[13]; out[13] = out[9]; out[9] = out[5]; out[5] = out[1]; out[1] = t;
t = out[2]; out[2] = out[10]; out[10] = t;
t = out[6]; out[6] = out[14]; out[14] = t;
t = out[3]; out[3] = out[7]; out[7] = out[11]; out[11] = out[15]; out[15] = t;
for (let i = 0; i < 16; i++) out[i] = _aesInvSbox[out[i]];
const ro = r * 16;
for (let i = 0; i < 16; i++) out[i] ^= rk[ro + i];
if (r > 0) {
for (let c = 0; c < 16; c += 4) {
const a0 = out[c], a1 = out[c + 1], a2 = out[c + 2], a3 = out[c + 3];
out[c] = _aesGmul(a0, 14) ^ _aesGmul(a1, 11) ^ _aesGmul(a2, 13) ^ _aesGmul(a3, 9);
out[c + 1] = _aesGmul(a0, 9) ^ _aesGmul(a1, 14) ^ _aesGmul(a2, 11) ^ _aesGmul(a3, 13);
out[c + 2] = _aesGmul(a0, 13) ^ _aesGmul(a1, 9) ^ _aesGmul(a2, 14) ^ _aesGmul(a3, 11);
out[c + 3] = _aesGmul(a0, 11) ^ _aesGmul(a1, 13) ^ _aesGmul(a2, 9) ^ _aesGmul(a3, 14);
}
}
}
return out;
}
function _aesCtr(keyBytes, alg, data) {
const ctrSrc = bytesOf(alg.counter, 'AES-CTR');
const lenBits = +alg.length;
if (ctrSrc.length !== 16 || !Number.isInteger(lenBits) || lenBits < 1 || lenBits > 128)
throw cryptoError('invalid AES-CTR parameters', 'OperationError');
const { rk, nr } = _aesExpand(keyBytes);
const ctr = new Uint8Array(ctrSrc);
const ks = new Uint8Array(16);
const out = new Uint8Array(data.length);
const fullBytes = lenBits >> 3;
const remBits = lenBits & 7;
const remMask = (1 << remBits) - 1;
for (let off = 0; off < data.length; off += 16) {
_aesEncBlock(rk, nr, ctr, ks);
const n = Math.min(16, data.length - off);
for (let i = 0; i < n; i++) out[off + i] = data[off + i] ^ ks[i];
let carry = 1;
for (let i = 15; i >= 16 - fullBytes && carry; i--) {
const s = ctr[i] + carry;
ctr[i] = s & 0xff;
carry = s >> 8;
}
if (remBits && carry) {
const idx = 15 - fullBytes;
ctr[idx] = (ctr[idx] & ~remMask) | ((ctr[idx] + carry) & remMask);
}
}
return out.buffer;
}
function _aesCbc(keyBytes, alg, data, isDec) {
const iv = bytesOf(alg.iv, 'AES-CBC');
if (iv.length !== 16)
throw cryptoError('invalid AES-CBC iv length', 'OperationError');
const { rk, nr } = _aesExpand(keyBytes);
const blk = new Uint8Array(16);
if (!isDec) {
const pad = 16 - (data.length % 16);
const total = data.length + pad;
const out = new Uint8Array(total);
let prev = iv;
for (let off = 0; off < total; off += 16) {
for (let i = 0; i < 16; i++) {
const b = (off + i < data.length) ? data[off + i] : pad;
blk[i] = b ^ prev[i];
}
const dst = out.subarray(off, off + 16);
_aesEncBlock(rk, nr, blk, dst);
prev = dst;
}
return out.buffer;
}
if (data.length < 16 || (data.length % 16) !== 0)
throw cryptoError('invalid AES-CBC ciphertext length', 'OperationError');
const out = new Uint8Array(data.length);
let prev = iv;
for (let off = 0; off < data.length; off += 16) {
const cur = data.subarray(off, off + 16);
_aesDecBlock(rk, nr, cur, blk);
for (let i = 0; i < 16; i++) out[off + i] = blk[i] ^ prev[i];
prev = cur;
}
const pad = out[out.length - 1];
if (pad < 1 || pad > 16)
throw cryptoError('AES-CBC bad padding', 'OperationError');
for (let i = out.length - pad; i < out.length; i++)
if (out[i] !== pad)
throw cryptoError('AES-CBC bad padding', 'OperationError');
return out.slice(0, out.length - pad).buffer;
}
function _ghashMul(x, y) {
const z = new Uint8Array(16);
const v = new Uint8Array(y);
for (let i = 0; i < 128; i++) {
if (x[i >> 3] & (0x80 >> (i & 7)))
for (let j = 0; j < 16; j++) z[j] ^= v[j];
const lsb = v[15] & 1;
for (let j = 15; j > 0; j--) v[j] = (v[j] >>> 1) | ((v[j - 1] & 1) << 7);
v[0] >>>= 1;
if (lsb) v[0] ^= 0xe1;
}
return z;
}
function _ghash(h, aad, ct) {
let y = new Uint8Array(16);
const feed = (buf) => {
for (let off = 0; off < buf.length; off += 16) {
const n = Math.min(16, buf.length - off);
for (let i = 0; i < n; i++) y[i] ^= buf[off + i];
y = _ghashMul(y, h);
}
};
feed(aad);
feed(ct);
const lenBlk = new Uint8Array(16);
const put64 = (off, bits) => {
const hi = Math.floor(bits / 0x100000000) >>> 0;
const lo = bits >>> 0;
lenBlk[off] = (hi >>> 24) & 0xff; lenBlk[off + 1] = (hi >>> 16) & 0xff;
lenBlk[off + 2] = (hi >>> 8) & 0xff; lenBlk[off + 3] = hi & 0xff;
lenBlk[off + 4] = (lo >>> 24) & 0xff; lenBlk[off + 5] = (lo >>> 16) & 0xff;
lenBlk[off + 6] = (lo >>> 8) & 0xff; lenBlk[off + 7] = lo & 0xff;
};
put64(0, aad.length * 8);
put64(8, ct.length * 8);
for (let i = 0; i < 16; i++) y[i] ^= lenBlk[i];
return _ghashMul(y, h);
}
function _gcmInc32(cb) {
let c = 1;
for (let i = 15; i >= 12 && c; i--) {
const s = cb[i] + c;
cb[i] = s & 0xff;
c = s >> 8;
}
}
function _aesGcm(keyBytes, alg, data, isDec) {
const iv = bytesOf(alg.iv, 'AES-GCM');
if (!iv.length)
throw cryptoError('invalid AES-GCM iv', 'OperationError');
const tagBits = alg.tagLength === undefined ? 128 : +alg.tagLength;
if (![32, 64, 96, 104, 112, 120, 128].includes(tagBits))
throw cryptoError('invalid AES-GCM tagLength', 'OperationError');
const tagBytes = tagBits >> 3;
const aad = alg.additionalData !== undefined ? bytesOf(alg.additionalData, 'AES-GCM') : new Uint8Array(0);
const { rk, nr } = _aesExpand(keyBytes);
const h = _aesEncBlock(rk, nr, new Uint8Array(16), new Uint8Array(16));
let j0;
if (iv.length === 12) {
j0 = new Uint8Array(16);
j0.set(iv, 0);
j0[15] = 1;
} else {
j0 = _ghash(h, new Uint8Array(0), iv);
}
const bodyLen = isDec ? data.length - tagBytes : data.length;
if (bodyLen < 0)
throw cryptoError('AES-GCM ciphertext too short', 'OperationError');
const bodyIn = isDec ? data.subarray(0, bodyLen) : data;
const bodyOut = new Uint8Array(bodyLen);
const cb = new Uint8Array(j0);
const ks = new Uint8Array(16);
for (let off = 0; off < bodyLen; off += 16) {
_gcmInc32(cb);
_aesEncBlock(rk, nr, cb, ks);
const n = Math.min(16, bodyLen - off);
for (let i = 0; i < n; i++) bodyOut[off + i] = bodyIn[off + i] ^ ks[i];
}
const s = _ghash(h, aad, isDec ? bodyIn : bodyOut);
const tagMask = _aesEncBlock(rk, nr, j0, new Uint8Array(16));
for (let i = 0; i < 16; i++) s[i] ^= tagMask[i];
if (isDec) {
let diff = 0;
for (let i = 0; i < tagBytes; i++) diff |= s[i] ^ data[bodyLen + i];
if (diff !== 0)
throw cryptoError('AES-GCM authentication failed', 'OperationError');
return bodyOut.buffer;
}
const res = new Uint8Array(bodyLen + tagBytes);
res.set(bodyOut, 0);
res.set(s.subarray(0, tagBytes), bodyLen);
return res.buffer;
}
function _aesCipher(alg, key, data, isDec) {
const name = algName(alg);
const k = keyFor(key, name, isDec ? 'decrypt' : 'encrypt');
const bytes = bytesOf(data, isDec ? 'decrypt' : 'encrypt');
if (api.aesCipher) {
if (name === 'AES-CTR') {
const ctr = bytesOf(alg.counter, 'AES-CTR');
const lenBits = +alg.length;
const res = api.aesCipher(1, k.bytes, bytes, ctr, lenBits | 0, null, !!isDec);
if (!res) throw cryptoError('invalid AES-CTR parameters', 'OperationError');
return res;
}
if (name === 'AES-CBC') {
const iv = bytesOf(alg.iv, 'AES-CBC');
const res = api.aesCipher(2, k.bytes, bytes, iv, 0, null, !!isDec);
if (!res) throw cryptoError('AES-CBC operation failed', 'OperationError');
return res;
}
if (name === 'AES-GCM') {
const iv = bytesOf(alg.iv, 'AES-GCM');
const tagBits = alg.tagLength === undefined ? 128 : +alg.tagLength;
const aad = alg.additionalData !== undefined ? bytesOf(alg.additionalData, 'AES-GCM') : null;
const res = api.aesCipher(3, k.bytes, bytes, iv, tagBits | 0, aad, !!isDec);
if (!res) throw cryptoError('AES-GCM operation failed', 'OperationError');
return res;
}
}
if (name === 'AES-CTR') return _aesCtr(k.bytes, alg, bytes);
if (name === 'AES-CBC') return _aesCbc(k.bytes, alg, bytes, isDec);
if (name === 'AES-GCM') return _aesGcm(k.bytes, alg, bytes, isDec);
throw cryptoError(name + ' is not supported', 'NotSupportedError');
}

subtle.encrypt = promised((alg, key, data) => _aesCipher(alg, key, data, false));
subtle.decrypt = promised((alg, key, data) => _aesCipher(alg, key, data, true));
subtle.generateKey = promised((alg, extractable, usages) => {
const name = algName(alg);
if (name === 'AES-CTR' || name === 'AES-CBC' || name === 'AES-GCM') {
const bits = +alg.length;
if (bits !== 128 && bits !== 192 && bits !== 256)
throw cryptoError('invalid AES key length', 'OperationError');
const raw = new Uint8Array(bits >> 3);
crypto.getRandomValues(raw);
return newKey(alg, raw, extractable, usages);
}
if (name === 'HMAC') {
const h = hashOf(alg.hash);
const bits = +alg.length || (/^SHA-(384|512)$/.test(h) ? 1024 : 512);
const raw = new Uint8Array(Math.ceil(bits / 8));
crypto.getRandomValues(raw);
return newKey(alg, raw, extractable, usages);
}
throw cryptoError('generateKey: ' + name + ' is not supported', 'NotSupportedError');
});
for (const k of ['wrapKey', 'unwrapKey'])
subtle[k] = () => Promise.reject(cryptoError(k + ' is not ' +
'supported', 'NotSupportedError'));
crypto.subtle = subtle;

/*
 * Web Workers: each a thread of script.c, with dom.js of its own
 * without a document; messages copied (QuickJS's serialization). The
 * page fetches the worker's script, as browsers do.
 */
const wsObjs = new Map();
const WS_TOKEN_RE = /^[!#$%&'*+\-.^_`|~0-9A-Za-z]+$/;
class WebSocket extends EventTarget {
	constructor(url, protocols = []) {
		super();
		if (arguments.length < 1)
			throw new TypeError("Failed to construct 'WebSocket': 1 argument required.");
		const rawUrl = String(url);
		let u;
		try {
			u = /^[a-zA-Z][a-zA-Z0-9+.-]*:/.test(rawUrl) ?
				new URL(rawUrl) : new URL(rawUrl, href);
		} catch (e) {
			throw new DOMException("The URL '" + rawUrl + "' is invalid.",
				'SyntaxError');
		}
		if (u.protocol === 'http:')
			u = new URL('ws:' + u.href.slice(5));
		else if (u.protocol === 'https:')
			u = new URL('wss:' + u.href.slice(6));
		if (u.protocol !== 'ws:' && u.protocol !== 'wss:')
			throw new DOMException("The URL's scheme must be either 'ws' or 'wss'.",
				'SyntaxError');
		if (u.hash)
			throw new DOMException("The URL contains a fragment identifier.",
				'SyntaxError');
		const pList = typeof protocols === 'string' ? [protocols] :
			(protocols == null ? [] : [...protocols].map(String));
		const seen = new Set();
		for (const p of pList) {
			if (!WS_TOKEN_RE.test(p) || seen.has(p))
				throw new DOMException("The subprotocol '" + p + "' is invalid.",
					'SyntaxError');
			seen.add(p);
		}
		this._url = u.href;
		this._origin = u.origin;
		this._protocol = '';
		this._extensions = '';
		this._binaryType = 'blob';
		this._bufferedAmount = 0;
		this._readyState = 0;
		this._id = api.wsOpen ? api.wsOpen(this._url, pList.join(', ')) : 0;
		if (this._id) {
			wsObjs.set(this._id, this);
		} else {
			addTimer(() => {
				if (this._readyState === 3) return;
				this._readyState = 3;
				dispatch(this, new Event('error'));
				dispatch(this, new CloseEvent('close', {
					code: 1006, reason: '', wasClean: false,
				}));
			}, 0, [], false);
		}
	}
	get url() { return this._url; }
	get readyState() { return this._readyState; }
	get bufferedAmount() { return this._bufferedAmount; }
	get extensions() { return this._extensions; }
	get protocol() { return this._protocol; }
	get binaryType() { return this._binaryType; }
	set binaryType(v) {
		if (v === 'blob' || v === 'arraybuffer')
			this._binaryType = v;
	}
	send(data) {
		if (this._readyState === 0)
			throw new DOMException('Still in CONNECTING state.', 'InvalidStateError');
		if (this._readyState !== 1 || !this._id || !api.wsSend)
			return;
		if (data instanceof Blob)
			api.wsSend(this._id, data._b, true);
		else if (data instanceof ArrayBuffer || ArrayBuffer.isView(data))
			api.wsSend(this._id, data, true);
		else
			api.wsSend(this._id, String(data), false);
	}
	close(code, reason) {
		let c = 0, r = '';
		if (code !== undefined) {
			c = Number(code) | 0;
			if (c !== 1000 && (c < 3000 || c > 4999))
				throw new DOMException('The code must be either 1000, or between 3000 and 4999.', 'InvalidAccessError');
		}
		if (reason !== undefined) {
			r = String(reason);
			if (new TextEncoder().encode(r).length > 123)
				throw new DOMException('The message must not be greater than 123 bytes.', 'SyntaxError');
		}
		if (this._readyState === 2 || this._readyState === 3)
			return;
		this._readyState = 2;
		if (this._id && api.wsClose)
			api.wsClose(this._id, c, r);
	}
}
for (const [k, v] of [['CONNECTING', 0], ['OPEN', 1], ['CLOSING', 2], ['CLOSED', 3]]) {
	Object.defineProperty(WebSocket, k, { value: v, enumerable: true });
	Object.defineProperty(WebSocket.prototype, k, { value: v, enumerable: true });
}
api.wsEvent = function (id, kind, code, wasClean, data) {
	const ws = wsObjs.get(id);
	if (!ws) return;
	if (kind === 1) {
		if (ws._readyState !== 0) return;
		ws._readyState = 1;
		ws._protocol = String(data || '');
		dispatch(ws, new Event('open'));
	} else if (kind === 2) {
		if (ws._readyState !== 1) return;
		dispatch(ws, new MessageEvent('message', {
			data: String(data || ''), origin: ws._origin,
		}));
	} else if (kind === 3) {
		if (ws._readyState !== 1) return;
		const payload = ws._binaryType === 'arraybuffer' ? data : new Blob([data]);
		dispatch(ws, new MessageEvent('message', {
			data: payload, origin: ws._origin,
		}));
	} else if (kind === 4) {
		dispatch(ws, new Event('error'));
	} else if (kind === 5) {
		wsObjs.delete(id);
		ws._id = 0;
		if (ws._readyState === 3) return;
		ws._readyState = 3;
		dispatch(ws, new CloseEvent('close', {
			code: code || 1006, reason: String(data || ''), wasClean: !!wasClean,
		}));
	}
};

const workerObjs = new Map();

class Worker extends EventTarget {
	constructor(url, opts = {}) {
		super();
		const u = api.resolve(href, String(url)) || String(url);
		const id = api.workerNew(u, !!(opts && opts.type === 'module'));
		if (!id)
			throw new DOMException('a worker from another origin: ' +
				u, 'SecurityError');
		this._id = id;
		workerObjs.set(id, this);
		const fail = (e) => api.workerEvent(id, 'error',
			'cannot load the worker ' + u + (e ? ': ' + e : ''));
		const local = localURL(u);
		if (local) {
			addTimer(() => api.workerRun(id,
				new TextDecoder().decode(local.body)), 0, [], false);
			return;
		}
		fetch(u).then((r) => {
			if (!r.ok)
				throw new Error('HTTP ' + r.status);
			return r.text();
		}).then((t) => api.workerRun(id, t), fail);
	}
	postMessage(data, transfer) {
		const xfer = unwrapTransfer(transfer);
		const portMap = new Map();
		const pids = extractTransferPorts(xfer, true, portMap);
		const payload = encodeTransferData(data, portMap);
		api.workerPost(this._id, payload, pids);
	}
	terminate() {
		api.workerStop(this._id);
		workerObjs.delete(this._id);
	}
}
function handlerProps(proto, events) {
	for (const ev of events)
		Object.defineProperty(proto, 'on' + ev, {
			get() {
				return (this[HANDLERS] && this[HANDLERS][ev]) || null;
			},
			set(v) {
				(this[HANDLERS] || (this[HANDLERS] =
					Object.create(null)))[ev] =
					typeof v === 'function' ? v : null;
			},
			configurable: true,
		});
}
handlerProps(WebSocket.prototype, ['open', 'message', 'error', 'close']);
handlerProps(Worker.prototype, ['message', 'error', 'messageerror']);
/* script.c: worker id's message or error for the page; id 0, the
 * page's message in a worker */
let _swWorkerDispatch = null;
const _swWorkers = new Map();

api.workerEvent = function (id, type, data, portIds) {
	const ports = [];
	const byId = new Map();
	if (type === 'message' && portIds && portIds.length) {
		for (const pid of portIds) {
			const p = new MessagePort();
			p._xid = pid;
			localPorts.set(pid, p);
			ports.push(p);
			byId.set(pid, p);
		}
	}
	if (id === 0 && api.serviceWorker && _swWorkerDispatch) {
		if (type === 'message') {
			data = decodeTransferData(data, byId);
			_swWorkerDispatch(data, ports);
		} else {
			dispatch(g, new ErrorEvent('error', { message: String(data),
				cancelable: true }));
		}
		return;
	}
	if (id && _swWorkers.has(id)) {
		const sw = _swWorkers.get(id);
		if (type === 'message') {
			data = decodeTransferData(data, byId);
			sw._onWorkerMessage(data, ports);
		} else {
			sw._onWorkerError(String(data));
		}
		return;
	}
	const t = id ? workerObjs.get(id) : g;
	if (!t)
		return;
	if (type === 'message') {
		data = decodeTransferData(data, byId);
		dispatch(t, new MessageEvent('message', { data, ports }));
	} else {
		dispatch(t, new ErrorEvent('error', { message: String(data),
			cancelable: true }));
	}
};

/*
 * Single-process, cross-platform ServiceWorker engine (main page + SW thread).
 * Registrations persist per origin via C pstore (api.swRegsLoad / swRegsSave).
 */
class ExtendableEvent extends Event {
	constructor(type, init = {}) {
		super(type, init);
		this._promises = [];
	}
	waitUntil(p) {
		this._promises.push(Promise.resolve(p));
	}
}
class FetchEvent extends ExtendableEvent {
	constructor(type, init = {}) {
		super(type, init);
		this.request = init.request || null;
		this.clientId = init.clientId || '';
		this.resultingClientId = init.resultingClientId || '';
		this.preloadResponse = Promise.resolve(undefined);
		this.handled = Promise.resolve(undefined);
		this._responded = false;
		this._responsePromise = null;
	}
	respondWith(r) {
		if (this._responded)
			throw new DOMException('FetchEvent already responded', 'InvalidStateError');
		this._responded = true;
		this._responsePromise = Promise.resolve(r);
		this._promises.push(this._responsePromise.catch(() => {}));
	}
}
class ExtendableMessageEvent extends ExtendableEvent {
	constructor(type, init = {}) {
		super(type, init);
		this.data = init.data === undefined ? null : init.data;
		this.origin = init.origin || '';
		this.lastEventId = init.lastEventId || '';
		this.source = init.source || null;
		this.ports = init.ports ? Array.from(init.ports) : [];
	}
}

class ServiceWorker extends EventTarget {
	constructor(scriptURL, state = 'parsed') {
		super();
		this.scriptURL = String(scriptURL);
		this._state = state;
		this._wid = 0;
		this._reg = null;
		this._pending = new Map();
		this._seq = 0;
		this._clientId = 'client-1';
	}
	get state() { return this._state; }
	_setState(s) {
		if (this._state === s) return;
		this._state = s;
		dispatch(this, new Event('statechange'));
	}
	_sendCtrl(msg, portIds) {
		if (!this._wid) return;
		const payload = encodeTransferData(msg, null);
		api.workerPost(this._wid, payload, portIds || []);
	}
	_rpc(msg, timeoutMs = 5000) {
		if (!this._wid) return Promise.resolve(null);
		const id = ++this._seq;
		msg.id = id;
		return new Promise((resolve) => {
			let done = false;
			const finish = (val) => {
				if (done) return;
				done = true;
				this._pending.delete(id);
				if (tm) timers.delete(tm);
				resolve(val);
			};
			const tm = timeoutMs > 0 ? addTimer(() => finish(null), timeoutMs, [], false) : 0;
			this._pending.set(id, finish);
			this._sendCtrl(msg, []);
		});
	}
	postMessage(data, transfer) {
		if (!this._wid) return;
		const xfer = unwrapTransfer(transfer);
		const portMap = new Map();
		const pids = extractTransferPorts(xfer, true, portMap);
		const payload = encodeTransferData({
			__tgs_sw: 'client_msg',
			origin: location.origin,
			clientUrl: href,
			clientId: this._clientId,
			data,
		}, portMap);
		api.workerPost(this._wid, payload, pids);
	}
	_onWorkerMessage(msg, ports) {
		if (msg && typeof msg === 'object' && msg.__tgs_sw) {
			if (msg.__tgs_sw === 'lifecycle_done' || msg.__tgs_sw === 'fetch_res') {
				const fn = this._pending.get(msg.id);
				if (fn) fn(msg);
				return;
			}
			if (msg.__tgs_sw === 'claim') {
				if (this._reg && _swContainer)
					_swContainer._setController(this._reg, this);
				return;
			}
			if (msg.__tgs_sw === 'sw_msg') {
				if (_swContainer) {
					const ev = new MessageEvent('message', {
						data: msg.data,
						origin: location.origin,
						source: this,
						ports,
					});
					dispatch(_swContainer, ev);
				}
				return;
			}
			if (msg.__tgs_sw === 'unregister' && this._reg) {
				this._reg.unregister();
				return;
			}
			return;
		}
		if (_swContainer) {
			dispatch(_swContainer, new MessageEvent('message', {
				data: msg, origin: location.origin, source: this, ports,
			}));
		}
	}
	_onWorkerError(text) {
		for (const fn of [...this._pending.values()])
			fn(null);
		this._pending.clear();
		dispatch(this, new ErrorEvent('error', { message: text, cancelable: true }));
	}
	_stop() {
		for (const fn of [...this._pending.values()])
			fn(null);
		this._pending.clear();
		if (this._wid) {
			_swWorkers.delete(this._wid);
			api.workerStop(this._wid);
			this._wid = 0;
		}
		if (_swContainer && _swContainer._controller === this) {
			_swContainer._controller = null;
			if (api.swScopeSet) api.swScopeSet('');
		}
		this._setState('redundant');
	}
}
handlerProps(ServiceWorker.prototype, ['statechange', 'error']);

class ServiceWorkerRegistration extends EventTarget {
	constructor(scope, scriptURL, updateViaCache = 'imports', isModule = false) {
		super();
		this.scope = scope;
		this._scriptURL = scriptURL;
		this._isModule = !!isModule;
		this.updateViaCache = updateViaCache || 'imports';
		this.installing = null;
		this.waiting = null;
		this.active = null;
		this._bootPromise = null;
		this._bootUrl = null;
		this.navigationPreload = {
			enable: () => Promise.resolve(),
			disable: () => Promise.resolve(),
			setHeaderValue: () => Promise.resolve(),
			getState: () => Promise.resolve({ enabled: false, headerValue: 'true' }),
		};
	}
	update() {
		return _swContainer ? _swContainer._bootReg(this, true) : Promise.resolve(this);
	}
	unregister() {
		if (this.installing) this.installing._stop();
		if (this.waiting) this.waiting._stop();
		if (this.active) this.active._stop();
		this.installing = this.waiting = this.active = null;
		if (_swContainer)
			return Promise.resolve(_swContainer._removeReg(this.scope));
		return Promise.resolve(false);
	}
	showNotification() { return Promise.resolve(); }
	getNotifications() { return Promise.resolve([]); }
}
handlerProps(ServiceWorkerRegistration.prototype, ['updatefound']);

function _swDefaultScope(scriptURL) {
	try {
		const u = new URL(scriptURL);
		const p = u.pathname;
		const i = p.lastIndexOf('/');
		u.pathname = i >= 0 ? p.slice(0, i + 1) : '/';
		u.search = '';
		u.hash = '';
		return u.href;
	} catch (_) {
		return scriptURL;
	}
}

class ServiceWorkerContainer extends EventTarget {
	constructor() {
		super();
		this._regs = new Map();
		this._controller = null;
		this._readyResolve = null;
		this._readyDone = false;
		this._readyPromise = new Promise((r) => { this._readyResolve = r; });
		this._hydrated = false;
	}
	get controller() { return this._controller; }
	get ready() {
		this._hydrate();
		return this._readyPromise;
	}
	startMessages() {}
	_resolveReady(reg) {
		if (!this._readyDone && reg && reg.active) {
			this._readyDone = true;
			this._readyResolve(reg);
		}
	}
	_setController(reg, sw) {
		const changed = this._controller !== sw;
		this._controller = sw;
		if (api.swScopeSet)
			api.swScopeSet(sw && reg && reg.scope ? reg.scope : '');
		if (reg && sw && sw.state === 'activated')
			this._resolveReady(reg);
		if (changed)
			dispatch(this, new Event('controllerchange'));
	}
	_saveRegs() {
		if (!api.swRegsSave) return;
		const arr = [];
		for (const reg of this._regs.values()) {
			arr.push({
				scope: reg.scope,
				scriptURL: reg._scriptURL,
				updateViaCache: reg.updateViaCache,
				isModule: reg._isModule,
			});
		}
		try { api.swRegsSave(JSON.stringify(arr)); } catch (_) {}
	}
	_matchScope(url) {
		const target = String(url || href);
		let best = null;
		for (const reg of this._regs.values()) {
			if (target.startsWith(reg.scope) && (!best || reg.scope.length > best.scope.length))
				best = reg;
		}
		return best;
	}
	_hydrate() {
		if (this._hydrated || api.worker) return;
		this._hydrated = true;
		if (!api.swRegsLoad) return;
		const raw = api.swRegsLoad();
		if (!raw) return;
		let arr;
		try { arr = JSON.parse(raw); } catch (_) { return; }
		if (!Array.isArray(arr) || !arr.length) return;
		for (const item of arr) {
			if (!item || !item.scope || !item.scriptURL) continue;
			if (!this._regs.has(item.scope)) {
				const reg = new ServiceWorkerRegistration(
					item.scope, item.scriptURL, item.updateViaCache, item.isModule);
				this._regs.set(item.scope, reg);
			}
		}
		const match = this._matchScope(href);
		if (match && !match.active)
			this._bootReg(match, false).catch(() => {});
	}
	_fetchScript(url) {
		const local = localURL(url);
		if (local)
			return Promise.resolve(new TextDecoder().decode(local.body));
		return doRequestAsync('GET', url, new Headers(), null, 'same-origin', 'same-origin').then((r) => {
			if (!r || r.opaque || r.status < 200 || r.status >= 300)
				throw new TypeError('Failed to fetch ServiceWorker script: ' + url);
			return bodyText(r.body || '');
		});
	}
	_bootReg(reg, isUpdate) {
		const url = reg._scriptURL;
		if (!isUpdate && reg._bootPromise && reg._bootUrl === url)
			return reg._bootPromise;
		reg._bootUrl = url;
		const p = this._fetchScript(url).then((src) => {
			const wid = api.workerNew(url, reg._isModule, true, reg.scope);
			if (!wid)
				throw new DOMException('ServiceWorker origin refused: ' + url, 'SecurityError');
			const sw = new ServiceWorker(url, 'installing');
			sw._wid = wid;
			sw._reg = reg;
			_swWorkers.set(wid, sw);
			if (reg.installing) reg.installing._stop();
			if (reg.waiting) reg.waiting._stop();
			if (isUpdate && reg.active)
				reg.active._stop();
			reg.installing = sw;
			dispatch(reg, new Event('updatefound'));
			api.workerRun(wid, src);
			return sw._rpc({ __tgs_sw: 'lifecycle', phase: 'install', clientUrl: href }, 8000).then((ir) => {
				if (!ir || !ir.ok) {
					sw._stop();
					if (reg.installing === sw) reg.installing = null;
					throw new TypeError('ServiceWorker install failed');
				}
				sw._setState('installed');
				reg.installing = null;
				reg.waiting = sw;
				sw._setState('activating');
				reg.waiting = null;
				reg.active = sw;
				return sw._rpc({ __tgs_sw: 'lifecycle', phase: 'activate', clientUrl: href }, 8000).then((ar) => {
					if (!ar || !ar.ok) {
						sw._stop();
						if (reg.active === sw) reg.active = null;
						throw new TypeError('ServiceWorker activate failed');
					}
					sw._setState('activated');
					if (href.startsWith(reg.scope))
						this._setController(reg, sw);
					return reg;
				});
			});
		});
		reg._bootPromise = p;
		p.then(() => {
			if (reg._bootPromise === p) reg._bootPromise = null;
		}, () => {
			if (reg._bootPromise === p) reg._bootPromise = null;
		});
		return p;
	}
	register(scriptURL, options = {}) {
		if (api.worker)
			return Promise.reject(new DOMException('Not available in worker', 'NotSupportedError'));
		this._hydrate();
		let u, scope;
		try {
			u = new URL(String(scriptURL), href);
			scope = options && options.scope
				? new URL(String(options.scope), href).href
				: _swDefaultScope(u.href);
		} catch (e) {
			return Promise.reject(new TypeError('Invalid ServiceWorker URL or scope'));
		}
		const sameOrig = u.origin === location.origin ||
			/^file:/i.test(u.protocol) || /^blob:/i.test(u.protocol);
		if (!sameOrig)
			return Promise.reject(new DOMException('Cross-origin ServiceWorker not allowed', 'SecurityError'));
		const isMod = !!(options && options.type === 'module');
		const uvc = (options && options.updateViaCache) || 'imports';
		let reg = this._regs.get(scope);
		const existed = !!reg;
		if (reg && reg._scriptURL === u.href && reg._isModule === isMod) {
			reg.updateViaCache = uvc;
			if (reg._bootPromise) {
				return reg._bootPromise.then((r) => {
					this._saveRegs();
					return r;
				});
			}
			if (reg.active && reg.active._wid) {
				if (href.startsWith(reg.scope))
					this._setController(reg, reg.active);
				this._saveRegs();
				return Promise.resolve(reg);
			}
		}
		if (!reg) {
			reg = new ServiceWorkerRegistration(scope, u.href, uvc, isMod);
			this._regs.set(scope, reg);
		} else {
			reg._scriptURL = u.href;
			reg._isModule = isMod;
			reg.updateViaCache = uvc;
		}
		return this._bootReg(reg, existed).then((r) => {
			this._saveRegs();
			return r;
		}, (err) => {
			if (!existed)
				this._regs.delete(scope);
			throw err;
		});
	}
	getRegistration(clientURL) {
		this._hydrate();
		const target = clientURL !== undefined
			? (api.resolve(href, String(clientURL)) || String(clientURL))
			: href;
		return Promise.resolve(this._matchScope(target) || undefined);
	}
	getRegistrations() {
		this._hydrate();
		return Promise.resolve(Array.from(this._regs.values()));
	}
	_removeReg(scope) {
		const had = this._regs.delete(scope);
		if (had) {
			if (this._controller && this._controller._reg && this._controller._reg.scope === scope) {
				this._controller = null;
				if (api.swScopeSet) api.swScopeSet('');
				dispatch(this, new Event('controllerchange'));
			}
			this._saveRegs();
		}
		return had;
	}
}
handlerProps(ServiceWorkerContainer.prototype, ['controllerchange', 'message', 'messageerror']);
const _swContainer = api.worker ? null : new ServiceWorkerContainer();

function _swInterceptFetch(req, timeoutMs = 20000) {
	if (!_swContainer || !_swContainer._controller || !_swContainer._controller._wid)
		return Promise.resolve(null);
	const sw = _swContainer._controller;
	const hdrs = [];
	req.headers.forEach((v, k) => hdrs.push([k, v]));
	let bodyBuf = null;
	if (req._body !== null && req._body !== undefined) {
		const u = bodyBytes(req._body);
		bodyBuf = bufferOf(u);
	}
	return sw._rpc({
		__tgs_sw: 'fetch',
		url: req.url,
		method: req.method,
		headers: hdrs,
		body: bodyBuf,
		credentials: req.credentials,
		mode: req.mode,
		clientId: sw._clientId,
	}, timeoutMs).then((res) => {
		if (!res || !res.handled)
			return null;
		const h = new Headers();
		if (Array.isArray(res.headers)) {
			for (const [k, v] of res.headers) {
				try { h.append(k, v); } catch (_) {}
			}
		}
		const r = new Response(res.body && res.body.byteLength ? res.body : null, {
			status: typeof res.status === 'number' ? res.status : 200,
			statusText: res.statusText || '',
			headers: h,
		});
		r.url = res.url || req.url;
		return r;
	});
}

if (!api.worker) {
	api.swCReq = (id, url, method, rawHeaders) => {
		try {
			const req = new Request(url, {
				method: method || 'GET',
				headers: rawHeaders ? parseHeaders(rawHeaders) : new Headers(),
				credentials: 'same-origin',
				mode: 'cors',
			});
			_swInterceptFetch(req, 20000).then((swRes) => {
				if (!swRes) {
					api.swCRes(id, false, 0, '', null);
					return;
				}
				let hstr = '';
				swRes.headers.forEach((v, k) => { hstr += k + ': ' + v + '\r\n'; });
				swRes.arrayBuffer().then((ab) => {
					api.swCRes(id, true, swRes.status || 200, hstr, ab);
				}, () => {
					api.swCRes(id, false, 0, '', null);
				});
			}, () => {
				api.swCRes(id, false, 0, '', null);
			});
		} catch (_) {
			api.swCRes(id, false, 0, '', null);
		}
	};
}

const CSS = {
	supports(a, b) {
		if (b !== undefined)
			return !!api.cssSupports('(' + String(a) + ':' + String(b) + ')');
		const s = String(a).trim();
		if (!s)
			return false;
		if (api.cssSupports(s))
			return true;
		/* 1-arg CSS.supports("display: flex") accepts a bare declaration */
		if (s[0] !== '(' && !/^not\b/i.test(s) && s.includes(':'))
			return !!api.cssSupports('(' + s + ')');
		return false;
	},
	escape: escapeIdent,
};

function getComputedStyle(el) {
	const pseudo = arguments[1];	/* optional: length is 1 */

	check(el);
	return computedStyle(el, pseudo ? String(pseudo).replace(/^:+/, '') :
		null);
}

function matchMedia(q) {
	q = String(q);
	return Object.assign(new EventTarget(), {
		media: q,
		get matches() { return api.media(q); },
		onchange: null,
		addListener() {},
		removeListener() {},
	});
}


const visualViewport = Object.assign(new EventTarget(), {
	get offsetLeft() { return 0; },
	get offsetTop() { return 0; },
	get pageLeft() { return api.viewport()[2]; },
	get pageTop() { return api.viewport()[3]; },
	get width() { return api.viewport()[0]; },
	get height() { return api.viewport()[1]; },
	get scale() { return 1; },
	onresize: null,
	onscroll: null,
});

const _CE_VOID = /^(img|br|hr|input|svg|canvas|video|audio|iframe)$/;
const _CE_SPECIAL_KEYS = new Set(['Shift','Control','Alt','Meta','Escape','Tab',
	'CapsLock','Insert','PageUp','PageDown','Pause','PrintScreen','ScrollLock',
	'NumLock','ContextMenu','Dead','Unidentified','Backspace','Delete','Enter',
	'ArrowLeft','ArrowRight','ArrowUp','ArrowDown','Home','End']);
let _ceMeasureCtx = null;
function _ceMeasure(el, text) {
	try {
		if (!_ceMeasureCtx && document) {
			const cv = document.createElement('canvas');
			_ceMeasureCtx = cv.getContext('2d');
		}
		if (_ceMeasureCtx) {
			const cs = el ? getComputedStyle(el) : null;
			const sz = (cs && cs.fontSize) || '15px';
			const fam = (cs && cs.fontFamily) || 'sans-serif';
			_ceMeasureCtx.font = sz + ' ' + fam;
			const w = _ceMeasureCtx.measureText(text).width;
			if (w > 0 || !text.length) return w;
		}
	} catch (_) {}
	const fs = el ? (parseFloat(getComputedStyle(el).fontSize) || 15) : 15;
	return text.length * fs * 0.55;
}
function _ceHost(n) {
	if (!n) return null;
	if (api.type(n) !== S_EL) n = api.parent(n);
	let host = null;
	while (n && api.type(n) === S_EL) {
		if (!n.isContentEditable) break;
		host = n;
		n = api.parent(n);
	}
	return host;
}
function _ceFireSelChange() {
	if (document) dispatch(document, new Event('selectionchange'));
}
function _ceLeafPoint(root, atEnd) {
	const r = new Range();
	if (!root) return r;
	const tw = new TreeWalker(root, NodeFilter.SHOW_TEXT, null);
	let first = null, last = null;
	for (let tn = tw.nextNode(); tn; tn = tw.nextNode()) {
		if (!first) first = tn;
		last = tn;
	}
	if (atEnd && last) { r.setStart(last, api.data(last).length); r.collapse(true); return r; }
	if (!atEnd && first) { r.setStart(first, 0); r.collapse(true); return r; }
	let target = root;
	while (target && api.type(target) === S_EL) {
		const ch = api.children(target, true);
		if (!ch.length) break;
		const pick = atEnd ? ch[ch.length - 1] : ch[0];
		if (_CE_VOID.test(api.name(pick))) break;
		target = pick;
	}
	const kids = api.children(target, false);
	if (kids.length === 1 && api.type(kids[0]) === S_EL && api.name(kids[0]) === 'br') {
		r.setStart(target, 0);
	} else {
		r.setStart(target, atEnd ? kids.length : 0);
	}
	r.collapse(true);
	return r;
}
function _ceValidRange(ce) {
	const r = selection._ranges[0];
	if (r && r.startContainer && r.startContainer.isConnected &&
	    r.endContainer && r.endContainer.isConnected &&
	    ce.contains(r.startContainer) && ce.contains(r.endContainer))
		return r;
	const nr = _ceLeafPoint(ce, true);
	selection._ranges = [nr];
	selection._backward = false;
	return nr;
}
function _ceSyncFieldSel(ce, r) {
	if (!ce || !r || typeof api.setFieldSel !== 'function') return;
	let pos = 0, aOff = -1, cOff = -1;
	const tw = new TreeWalker(ce, NodeFilter.SHOW_TEXT, null);
	for (let tn = tw.nextNode(); tn; tn = tw.nextNode()) {
		const d = api.data(tn);
		if (tn === r.startContainer) aOff = pos + utf8Len(d, r.startOffset);
		if (tn === r.endContainer) cOff = pos + utf8Len(d, r.endOffset);
		pos += utf8Len(d, d.length);
	}
	if (cOff < 0) cOff = pos;
	if (aOff < 0) aOff = cOff;
	api.setFieldSel(ce, aOff, cOff);
}
function _ceHitPoint(ce, hitEl, cx, cy, shift) {
	let block = (hitEl && ce.contains(hitEl) && hitEl !== ce) ? hitEl : ce;
	if (block === ce) {
		let best = null, bestDist = 1e9;
		for (const ch of api.children(ce, true)) {
			const br = ch.getBoundingClientRect();
			if (br.height <= 0) continue;
			const dist = cy < br.top ? br.top - cy : cy > br.bottom ? cy - br.bottom : 0;
			if (dist < bestDist) { bestDist = dist; best = ch; }
		}
		if (best && !_CE_VOID.test(api.name(best))) block = best;
	}
	if (api.type(block) === S_EL && _CE_VOID.test(api.name(block))) {
		const p = api.parent(block);
		if (p && ce.contains(p)) {
			const br = block.getBoundingClientRect();
			const off = _childIdx(block) + (cx >= br.left + br.width * 0.5 ? 1 : 0);
			if (shift && selection._ranges[0]) selection.extend(p, off);
			else selection.collapse(p, off);
			_ceSyncFieldSel(ce, selection._ranges[0]);
			_ceFireSelChange();
			return;
		}
	}
	const items = [];
	const tw = new TreeWalker(block, NodeFilter.SHOW_TEXT | NodeFilter.SHOW_ELEMENT, null);
	for (let n = tw.nextNode(); n; n = tw.nextNode()) {
		if (api.type(n) === S_TEXT && api.data(n).length > 0) items.push(n);
		else if (api.type(n) === S_EL && api.name(n) === 'img') items.push(n);
	}
	if (!items.length) {
		const nr = _ceLeafPoint(block, false);
		if (shift && selection._ranges[0]) selection.extend(nr.startContainer, nr.startOffset);
		else { selection._ranges = [nr]; selection._backward = false; }
		_ceSyncFieldSel(ce, selection._ranges[0]);
		_ceFireSelChange();
		return;
	}
	const br = block.getBoundingClientRect();
	const cs = getComputedStyle(block);
	const padL = parseFloat(cs.paddingLeft) || 0;
	const padR = parseFloat(cs.paddingRight) || 0;
	const rtl = cs.direction === 'rtl';
	let x = rtl ? (br.right - padR) : (br.left + padL);
	let bestNode = items[items.length - 1], bestOff = api.type(bestNode) === S_TEXT ? api.data(bestNode).length : _childIdx(bestNode) + 1;
	if (api.type(bestNode) !== S_TEXT) bestNode = api.parent(bestNode) || block;
	let bestDist = 1e9;
	for (const it of items) {
		if (api.type(it) === S_EL) {
			const ir = it.getBoundingClientRect();
			const p = api.parent(it) || block, idx = _childIdx(it);
			const dL = Math.abs(cx - ir.left), dR = Math.abs(cx - ir.right);
			if (dL < bestDist) { bestDist = dL; bestNode = p; bestOff = rtl ? idx + 1 : idx; }
			if (dR < bestDist) { bestDist = dR; bestNode = p; bestOff = rtl ? idx : idx + 1; }
			x = rtl ? ir.left : ir.right;
			continue;
		}
		const txt = api.data(it);
		const pel = it.parentElement || block;
		for (let i = 0; i <= txt.length; i++) {
			if (i > 0 && i < txt.length) {
				const cc = txt.charCodeAt(i);
				if (cc >= 0xdc00 && cc <= 0xdfff) continue;
			}
			const w = _ceMeasure(pel, txt.slice(0, i));
			const px = rtl ? (x - w) : (x + w);
			const d = Math.abs(cx - px);
			if (d < bestDist) { bestDist = d; bestNode = it; bestOff = i; }
		}
		const fullW = _ceMeasure(pel, txt);
		x = rtl ? (x - fullW) : (x + fullW);
	}
	if (shift && selection._ranges[0]) selection.extend(bestNode, bestOff);
	else selection.collapse(bestNode, bestOff);
	_ceSyncFieldSel(ce, selection._ranges[0]);
	_ceFireSelChange();
}
function _cePrevUnit(s, o) {
	if (o <= 0) return 0;
	let n = o - 1;
	if (n > 0) {
		const lo = s.charCodeAt(n), hi = s.charCodeAt(n - 1);
		if (lo >= 0xdc00 && lo <= 0xdfff && hi >= 0xd800 && hi <= 0xdbff) n--;
	}
	return n;
}
function _ceNextUnit(s, o) {
	if (o >= s.length) return s.length;
	let n = o + 1;
	if (n < s.length) {
		const hi = s.charCodeAt(o), lo = s.charCodeAt(n);
		if (hi >= 0xd800 && hi <= 0xdbff && lo >= 0xdc00 && lo <= 0xdfff) n++;
	}
	return n;
}
function _ceWordStart(s, o) {
	let i = o;
	while (i > 0 && /\s/.test(s[i - 1])) i--;
	while (i > 0 && !/\s/.test(s[i - 1])) i--;
	return i;
}
function _ceWordEnd(s, o) {
	let i = o;
	while (i < s.length && /\s/.test(s[i])) i++;
	while (i < s.length && !/\s/.test(s[i])) i++;
	return i;
}
function _ceStepCaret(ce, node, off, dir, ctrl) {
	if (api.type(node) === S_TEXT) {
		const d = api.data(node);
		if (dir < 0 && off > 0) return [node, ctrl ? _ceWordStart(d, off) : _cePrevUnit(d, off)];
		if (dir > 0 && off < d.length) return [node, ctrl ? _ceWordEnd(d, off) : _ceNextUnit(d, off)];
	}
	const leaves = [];
	const tw = new TreeWalker(ce, NodeFilter.SHOW_TEXT | NodeFilter.SHOW_ELEMENT, null);
	for (let n = tw.nextNode(); n; n = tw.nextNode()) {
		if (api.type(n) === S_TEXT) leaves.push(n);
		else if (api.type(n) === S_EL && _CE_VOID.test(api.name(n))) leaves.push(n);
	}
	if (!leaves.length) return [node, off];
	if (dir < 0) {
		for (let i = leaves.length - 1; i >= 0; i--) {
			const l = leaves[i];
			if (l === node) continue;
			if (_cmpPoint(l, api.type(l) === S_TEXT ? api.data(l).length : 0, node, off) <= 0) {
				if (api.type(l) === S_TEXT) {
					const d = api.data(l);
					return [l, d.length > 0 ? _cePrevUnit(d, d.length) : 0];
				}
				const p = api.parent(l);
				if (p) return [p, _childIdx(l)];
			}
		}
	} else {
		for (let i = 0; i < leaves.length; i++) {
			const l = leaves[i];
			if (l === node) continue;
			if (_cmpPoint(l, 0, node, off) >= 0) {
				if (api.type(l) === S_TEXT) {
					const d = api.data(l);
					return [l, d.length > 0 ? _ceNextUnit(d, 0) : 0];
				}
				const p = api.parent(l);
				if (p) return [p, _childIdx(l) + 1];
			}
		}
	}
	return [node, off];
}
function _ceMoveCaret(ce, key, shift, ctrl) {
	if (ctrl && (key === 'a' || key === 'A')) {
		selection.selectAllChildren(ce);
		_ceSyncFieldSel(ce, selection._ranges[0]);
		_ceFireSelChange();
		return;
	}
	const r = _ceValidRange(ce);
	if (key === 'Home' || key === 'ArrowUp') {
		const p = _ceLeafPoint(ce, false);
		if (shift) selection.extend(p.startContainer, p.startOffset);
		else selection.collapse(p.startContainer, p.startOffset);
	} else if (key === 'End' || key === 'ArrowDown') {
		const p = _ceLeafPoint(ce, true);
		if (shift) selection.extend(p.startContainer, p.startOffset);
		else selection.collapse(p.startContainer, p.startOffset);
	} else if (key === 'ArrowLeft' || key === 'ArrowRight') {
		const dir = key === 'ArrowRight' ? 1 : -1;
		if (!r.collapsed && !shift) {
			r.collapse(dir < 0);
			selection._backward = false;
		} else {
			const curN = selection.focusNode || r.endContainer;
			const curO = selection.focusOffset;
			const [nn, no] = _ceStepCaret(ce, curN, curO, dir, ctrl);
			if (shift) selection.extend(nn, no);
			else selection.collapse(nn, no);
		}
	}
	_ceSyncFieldSel(ce, selection._ranges[0]);
	_ceFireSelChange();
}
function _ceApplyEdit(ce, inputType, data) {
	const r = _ceValidRange(ce);
	const bev = new InputEvent('beforeinput', {
		bubbles: true, cancelable: true, composed: true,
		inputType, data: data === undefined ? null : data,
		targetRanges: [r.cloneRange()],
	});
	bev.isTrusted = true;
	if (!dispatch(ce, bev))
		return;
	const wasCollapsed = r.collapsed;
	if (!wasCollapsed)
		r.deleteContents();
	if (inputType === 'insertText' || inputType === 'insertFromPaste') {
		const txt = data == null ? '' : String(data);
		if (txt.length) {
			if (api.type(r.startContainer) === S_TEXT) {
				const o = r.startOffset;
				r.startContainer.insertData(o, txt);
				r.setStart(r.startContainer, o + txt.length);
				r.collapse(true);
			} else {
				let host = r.startContainer, off = r.startOffset;
				if (host === ce) {
					const kids = api.children(ce, true);
					if (kids.length && !_CE_VOID.test(api.name(kids[kids.length - 1]))) {
						const lp = _ceLeafPoint(kids[Math.min(off, kids.length - 1)], true);
						host = lp.startContainer; off = lp.startOffset;
					}
				}
				if (api.type(host) === S_TEXT) {
					host.insertData(off, txt);
					r.setStart(host, off + txt.length);
					r.collapse(true);
				} else {
					const ch = api.children(host, false);
					const prev = off > 0 ? ch[off - 1] : null;
					if (prev && api.type(prev) === S_TEXT) {
						const po = api.data(prev).length;
						prev.insertData(po, txt);
						r.setStart(prev, po + txt.length);
						r.collapse(true);
					} else {
						const tn = document.createTextNode(txt);
						const ref = ch[off] || null;
						insert(host, tn, ref);
						if (ref && api.type(ref) === S_EL && api.name(ref) === 'br' && ch.length === 1)
							api.remove(ref);
						r.setStart(tn, txt.length);
						r.collapse(true);
					}
				}
			}
		}
	} else if (inputType === 'deleteContentBackward' || inputType === 'deleteWordBackward') {
		if (wasCollapsed) {
			const word = inputType === 'deleteWordBackward';
			if (api.type(r.startContainer) === S_TEXT && r.startOffset > 0) {
				const d = api.data(r.startContainer);
				const lo = word ? _ceWordStart(d, r.startOffset) : _cePrevUnit(d, r.startOffset);
				r.startContainer.deleteData(lo, r.startOffset - lo);
				r.setStart(r.startContainer, lo);
				r.collapse(true);
			} else {
				let target = null;
				if (api.type(r.startContainer) === S_EL && r.startOffset > 0)
					target = api.children(r.startContainer, false)[r.startOffset - 1] || null;
				else {
					const tw = new TreeWalker(ce, NodeFilter.SHOW_TEXT | NodeFilter.SHOW_ELEMENT, null);
					for (let n = tw.nextNode(); n; n = tw.nextNode()) {
						if (n === r.startContainer) break;
						if (api.type(n) === S_TEXT && api.data(n).length > 0) target = n;
						else if (api.type(n) === S_EL && _CE_VOID.test(api.name(n))) target = n;
					}
				}
				if (target && api.type(target) === S_TEXT) {
					const d = api.data(target);
					if (d.length > 0) {
						const lo = word ? _ceWordStart(d, d.length) : _cePrevUnit(d, d.length);
						target.deleteData(lo, d.length - lo);
						r.setStart(target, lo);
						r.collapse(true);
					}
				} else if (target && api.parent(target)) {
					const p = api.parent(target), idx = _childIdx(target);
					api.remove(target);
					r.setStart(p, idx);
					r.collapse(true);
				}
			}
		}
	} else if (inputType === 'deleteContentForward' || inputType === 'deleteWordForward') {
		if (wasCollapsed) {
			const word = inputType === 'deleteWordForward';
			if (api.type(r.startContainer) === S_TEXT && r.startOffset < api.data(r.startContainer).length) {
				const d = api.data(r.startContainer);
				const hi = word ? _ceWordEnd(d, r.startOffset) : _ceNextUnit(d, r.startOffset);
				r.startContainer.deleteData(r.startOffset, hi - r.startOffset);
				r.collapse(true);
			} else {
				let target = null;
				if (api.type(r.startContainer) === S_EL)
					target = api.children(r.startContainer, false)[r.startOffset] || null;
				else {
					const tw = new TreeWalker(ce, NodeFilter.SHOW_TEXT | NodeFilter.SHOW_ELEMENT, null);
					let seen = false;
					for (let n = tw.nextNode(); n; n = tw.nextNode()) {
						if (n === r.startContainer) { seen = true; continue; }
						if (!seen) continue;
						if ((api.type(n) === S_TEXT && api.data(n).length > 0) ||
						    (api.type(n) === S_EL && _CE_VOID.test(api.name(n)))) { target = n; break; }
					}
				}
				if (target && api.type(target) === S_TEXT) {
					const d = api.data(target);
					if (d.length > 0) {
						const hi = word ? _ceWordEnd(d, 0) : _ceNextUnit(d, 0);
						target.deleteData(0, hi);
					}
				} else if (target && api.parent(target)) {
					api.remove(target);
				}
			}
		}
	} else if (inputType === 'insertLineBreak' || inputType === 'insertParagraph') {
		const br = document.createElement('br');
		r.insertNode(br);
		r.setStartAfter(br);
		r.collapse(true);
	}
	selection._ranges = [r];
	selection._backward = false;
	_ceSyncFieldSel(ce, r);
	_ceFireSelChange();
	const iev = new InputEvent('input', {
		bubbles: true, cancelable: false, composed: true,
		inputType, data: data === undefined ? null : data,
	});
	iev.isTrusted = true;
	dispatch(ce, iev);
}
function _ceKeyDefault(ce, ev) {
	const k = ev.key;
	if (!k) return;
	if (k === 'ArrowLeft' || k === 'ArrowRight' || k === 'ArrowUp' || k === 'ArrowDown' ||
	    k === 'Home' || k === 'End' || (ev.ctrlKey && !ev.altKey && (k === 'a' || k === 'A'))) {
		_ceMoveCaret(ce, k, ev.shiftKey, ev.ctrlKey);
		return;
	}
	if (k === 'Backspace') {
		_ceApplyEdit(ce, ev.ctrlKey ? 'deleteWordBackward' : 'deleteContentBackward', null);
		return;
	}
	if (k === 'Delete') {
		_ceApplyEdit(ce, ev.ctrlKey ? 'deleteWordForward' : 'deleteContentForward', null);
		return;
	}
	if (k === 'Enter' && !ev.ctrlKey && !ev.altKey && !ev.metaKey) {
		_ceApplyEdit(ce, ev.shiftKey ? 'insertLineBreak' : 'insertParagraph', null);
		return;
	}
	if (!ev.ctrlKey && !ev.altKey && !ev.metaKey && !_CE_SPECIAL_KEYS.has(k) && !/^F\d{1,2}$/.test(k)) {
		_ceApplyEdit(ce, 'insertText', k);
	}
}

const selection = {
	_ranges: [],
	_backward: false,
	_active() {
		const r = this._ranges[0];
		if (r && r.startContainer && r.startContainer.isConnected &&
		    r.endContainer && r.endContainer.isConnected)
			return r;
		if (this._ranges.length) this._ranges.length = 0;
		return this._fallback();
	},
	_fallback() {
		if (activeElement && activeElement.isContentEditable) {
			const ce = _ceHost(activeElement) || activeElement;
			return _ceLeafPoint(ce, true);
		}
		return null;
	},
	get rangeCount() { return this._active() ? 1 : 0; },
	get isCollapsed() { const r = this._active(); return r ? r.collapsed : true; },
	get type() { return this.rangeCount ? (this.isCollapsed ? 'Caret' : 'Range') : 'None'; },
	get anchorNode() { const r = this._active(); return r ? (this._backward ? r.endContainer : r.startContainer) : null; },
	get focusNode() { const r = this._active(); return r ? (this._backward ? r.startContainer : r.endContainer) : null; },
	get anchorOffset() { const r = this._active(); return r ? (this._backward ? r.endOffset : r.startOffset) : 0; },
	get focusOffset() { const r = this._active(); return r ? (this._backward ? r.startOffset : r.endOffset) : 0; },
	removeAllRanges() { this._ranges.length = 0; this._backward = false; },
	addRange(r) { if (r) { this._ranges = [r]; this._backward = false; } },
	getRangeAt(i) { return (i === 0 ? this._active() : this._ranges[i]) || new Range(); },
	collapse(n, o = 0) {
		if (!n) { this._ranges.length = 0; this._backward = false; return; }
		const r = new Range();
		r.setStart(n, o); r.collapse(true);
		this._ranges = [r]; this._backward = false;
	},
	collapseToStart() { const r = this._active(); if (r) { r.collapse(true); this._ranges = [r]; this._backward = false; } },
	collapseToEnd() { const r = this._active(); if (r) { r.collapse(false); this._ranges = [r]; this._backward = false; } },
	selectAllChildren(n) { if (!n) return; const r = new Range(); r.selectNodeContents(n); this._ranges = [r]; this._backward = false; },
	setBaseAndExtent(an, ao, fn, fo) {
		if (!an) return;
		fn = fn || an; ao = ao || 0; fo = fo || 0;
		const r = new Range();
		if (_cmpPoint(an, ao, fn, fo) > 0) {
			r.setStart(fn, fo); r.setEnd(an, ao);
			this._backward = true;
		} else {
			r.setStart(an, ao); r.setEnd(fn, fo);
			this._backward = false;
		}
		this._ranges = [r];
	},
	extend(n, o = 0) {
		if (!n) return;
		const an = this.anchorNode || n, ao = this.anchorNode ? this.anchorOffset : o;
		this.setBaseAndExtent(an, ao, n, o);
	},
	deleteFromDocument() { const r = this._active(); if (r) r.deleteContents(); },
	containsNode(n) {
		const r = this._active();
		return !!(r && n && (r.startContainer === n || r.endContainer === n ||
			(r.commonAncestorContainer && r.commonAncestorContainer.contains(n))));
	},
	toString() { const r = this._active(); return r ? r.toString() : ''; },
	empty() { this._ranges.length = 0; this._backward = false; },
};

/*
 * Intl: lightweight multilingual internationalization with full locale
 * parsing (-u-ca-*, -u-nu-*), Persian (Solar Hijri / Jalali) calendar,
 * Arabic/Persian digits, localized formatting, Persian collation, and
 * common timezone offsets.
 */
const INTL_MONTHS_GREG = {
	en: ['January', 'February', 'March', 'April', 'May', 'June',
		'July', 'August', 'September', 'October', 'November', 'December'],
	fa: ['ژانویه', 'فوریه', 'مارس', 'آوریل', 'مه', 'ژوئن',
		'ژوئیه', 'اوت', 'سپتامبر', 'اکتبر', 'نوامبر', 'دسامبر'],
	ar: ['يناير', 'فبراير', 'مارس', 'أبريل', 'مايو', 'يونيو',
		'يوليو', 'أغسطس', 'سبتمبر', 'أكتوبر', 'نوفمبر', 'ديسمبر'],
	de: ['Januar', 'Februar', 'März', 'April', 'Mai', 'Juni',
		'Juli', 'August', 'September', 'Oktober', 'November', 'Dezember'],
	fr: ['janvier', 'février', 'mars', 'avril', 'mai', 'juin',
		'juillet', 'août', 'septembre', 'octobre', 'novembre', 'décembre'],
	es: ['enero', 'febrero', 'marzo', 'abril', 'mayo', 'junio',
		'julio', 'agosto', 'septiembre', 'octubre', 'noviembre', 'diciembre'],
	ru: ['январь', 'февраль', 'март', 'апрель', 'май', 'июнь',
		'июль', 'август', 'сентябрь', 'октябрь', 'ноябрь', 'декабрь'],
	tr: ['Ocak', 'Şubat', 'Mart', 'Nisan', 'Mayıs', 'Haziran',
		'Temmuz', 'Ağustos', 'Eylül', 'Ekim', 'Kasım', 'Aralık'],
};
const INTL_MONTHS_PERSIAN = {
	fa: ['فروردین', 'اردیبهشت', 'خرداد', 'تیر', 'مرداد', 'شهریور',
		'مهر', 'آبان', 'آذر', 'دی', 'بهمن', 'اسفند'],
	en: ['Farvardin', 'Ordibehesht', 'Khordad', 'Tir', 'Mordad', 'Shahrivar',
		'Mehr', 'Aban', 'Azar', 'Dey', 'Bahman', 'Esfand'],
	ar: ['فروردين', 'أرديبهشت', 'خرداد', 'تير', 'مرداد', 'شهريور',
		'مهر', 'آبان', 'آذر', 'دي', 'بهمن', 'إسفند'],
};
const INTL_DAYS_LOC = {
	en: ['Sunday', 'Monday', 'Tuesday', 'Wednesday', 'Thursday', 'Friday', 'Saturday'],
	fa: ['یکشنبه', 'دوشنبه', 'سه‌شنبه', 'چهارشنبه', 'پنجشنبه', 'جمعه', 'شنبه'],
	ar: ['الأحد', 'الاثنين', 'الثلاثاء', 'الأربعاء', 'الخميس', 'الجمعة', 'السبت'],
	de: ['Sonntag', 'Montag', 'Dienstag', 'Mittwoch', 'Donnerstag', 'Freitag', 'Samstag'],
	fr: ['dimanche', 'lundi', 'mardi', 'mercredi', 'jeudi', 'vendredi', 'samedi'],
	es: ['domingo', 'lunes', 'martes', 'miércoles', 'jueves', 'viernes', 'sábado'],
	ru: ['воскресенье', 'понедельник', 'вторник', 'среда', 'четверг', 'пятница', 'суббота'],
	tr: ['Pazar', 'Pazartesi', 'Salı', 'Çarşamba', 'Perşembe', 'Cuma', 'Cumartesi'],
};
const INTL_DIGITS = {
	latn: '0123456789',
	arabext: '۰۱۲۳۴۵۶۷۸۹',
	arab: '٠١٢٣٤٥٦٧٨٩',
};
const INTL_TZ_OFFSETS = {
	'UTC': 0, 'GMT': 0, 'Etc/UTC': 0, 'Etc/GMT': 0,
	'Asia/Tehran': 210, 'Iran': 210,
	'Asia/Dubai': 240, 'Asia/Riyadh': 180, 'Asia/Baghdad': 180,
	'Europe/Istanbul': 180, 'Europe/Moscow': 180,
	'Europe/London': 0, 'Europe/Berlin': 60, 'Europe/Paris': 60,
	'Europe/Madrid': 60, 'Asia/Tokyo': 540, 'Asia/Shanghai': 480,
	'Asia/Kolkata': 330, 'America/New_York': -300, 'America/Los_Angeles': -480,
};

function intlLocale(l) {
	const v = Array.isArray(l) ? l[0] : l;
	return typeof v === 'string' && v ? v.replace(/_/g, '-') : 'en-US';
}
function intlParseLocale(tag) {
	const raw = intlLocale(tag);
	const parts = raw.split('-');
	const lang = (parts[0] || 'en').toLowerCase();
	let region, script, calendar, numberingSystem;
	const uIdx = parts.findIndex((p) => p.toLowerCase() === 'u');
	const baseParts = uIdx >= 0 ? parts.slice(0, uIdx) : parts;
	for (let i = 1; i < baseParts.length; i++) {
		if (!script && /^[A-Za-z]{4}$/.test(baseParts[i]))
			script = baseParts[i][0].toUpperCase() + baseParts[i].slice(1).toLowerCase();
		else if (!region && /^([A-Za-z]{2}|\d{3})$/.test(baseParts[i]))
			region = baseParts[i].toUpperCase();
	}
	if (uIdx >= 0) {
		for (let i = uIdx + 1; i + 1 < parts.length; i += 2) {
			const k = parts[i].toLowerCase(), v = parts[i + 1].toLowerCase();
			if (k === 'ca') calendar = v;
			else if (k === 'nu') numberingSystem = v;
		}
	}
	return { raw, lang, region, script, calendar, numberingSystem };
}
function intlDefaultNu(parsed) {
	if (parsed.numberingSystem && INTL_DIGITS[parsed.numberingSystem])
		return parsed.numberingSystem;
	if (parsed.lang === 'fa') return 'arabext';
	if (parsed.lang === 'ar' && (!parsed.region || !/^(MA|DZ|TN|LY)$/.test(parsed.region)))
		return 'arab';
	return 'latn';
}
function intlTranslit(s, nu) {
	const d = INTL_DIGITS[nu];
	if (!d || nu === 'latn') return s;
	let out = '';
	for (let i = 0; i < s.length; i++) {
		const c = s.charCodeAt(i);
		out += (c >= 48 && c <= 57) ? d[c - 48] : s[i];
	}
	return out;
}
function intlGroup(s, sep = ',') {
	return s.replace(/\B(?=(\d{3})+(?!\d))/g, sep);
}
function intlNumSeps(lang, nu) {
	if (lang === 'fa') return nu === 'arabext' ? ['٬', '٫'] : [',', '.'];
	if (lang === 'ar') return nu === 'arab' ? ['٬', '٫'] : [',', '.'];
	if (lang === 'de' || lang === 'es' || lang === 'tr') return ['.', ','];
	if (lang === 'fr' || lang === 'ru') return ['\u00a0', ','];
	return [',', '.'];
}

/* Exact Gregorian <-> Persian (Solar Hijri / Jalali) via Julian Day Number */
function _gregToJdn(gy, gm, gd) {
	const a = Math.floor((14 - gm) / 12);
	const y = gy + 4800 - a;
	const m = gm + 12 * a - 3;
	return gd + Math.floor((153 * m + 2) / 5) + 365 * y +
		Math.floor(y / 4) - Math.floor(y / 100) + Math.floor(y / 400) - 32045;
}
function _jalaliBreaks(jy) {
	const breaks = [-61, 9, 38, 199, 426, 686, 756, 818, 1111, 1181,
		1210, 1635, 2060, 2097, 2192, 2262, 2324, 2394, 2456, 3178];
	const gy = jy + 621;
	let leapJ = -14, jp = breaks[0], jump = 0;
	for (let i = 1; i < breaks.length; i++) {
		const jm = breaks[i];
		jump = jm - jp;
		if (jy < jm) break;
		leapJ += Math.floor(jump / 33) * 8 + Math.floor((jump % 33) / 4);
		jp = jm;
	}
	let n = jy - jp;
	leapJ += Math.floor(n / 33) * 8 + Math.floor(((n % 33) + 3) / 4);
	if ((jump % 33) === 4 && jump - n === 4) leapJ++;
	const leapG = Math.floor(gy / 4) - Math.floor((Math.floor(gy / 100) + 1) * 3 / 4) - 150;
	const march = 20 + leapJ - leapG;
	return { gy, march };
}
function _jalaliToJdn(jy, jm, jd) {
	const { gy, march } = _jalaliBreaks(jy);
	return _gregToJdn(gy, 3, march) + (jm - 1) * 31 - Math.floor(jm / 7) * (jm - 7) + jd - 1;
}
function _gregToJalali(gy, gm, gd) {
	const jdn = _gregToJdn(gy, gm, gd);
	let jy = gy - 621;
	let { march } = _jalaliBreaks(jy);
	let jdn1f = _gregToJdn(gy, 3, march);
	let k = jdn - jdn1f;
	if (k < 0) {
		jy--;
		march = _jalaliBreaks(jy).march;
		jdn1f = _gregToJdn(gy - 1, 3, march);
		k = jdn - jdn1f;
	}
	let jm, jd;
	if (k <= 185) {
		jm = 1 + Math.floor(k / 31);
		jd = 1 + (k % 31);
	} else {
		k -= 186;
		jm = 7 + Math.floor(k / 30);
		jd = 1 + (k % 30);
	}
	return [jy, jm, jd];
}
function _tzOffsetMinutes(tz) {
	if (!tz) return null;
	if (tz in INTL_TZ_OFFSETS) return INTL_TZ_OFFSETS[tz];
	let m = /^Etc\/GMT([+-])(\d+)$/i.exec(tz);
	if (m) return (m[1] === '+' ? -1 : 1) * parseInt(m[2], 10) * 60;
	m = /^([+-])(\d{2}):?(\d{2})$/.exec(tz);
	if (m) return (m[1] === '+' ? 1 : -1) * (parseInt(m[2], 10) * 60 + parseInt(m[3], 10));
	return null;
}

class IntlNumberFormat {
	constructor(locales, o) {
		this._p = intlParseLocale(locales);
		this._l = this._p.raw;
		this._o = Object.assign({}, o);
		const reqNu = (this._o.numberingSystem || '').toLowerCase();
		this._nu = INTL_DIGITS[reqNu] ? reqNu : intlDefaultNu(this._p);
	}
	_parts(v) {
		const o = this._o, lang = this._p.lang, nu = this._nu;
		const [gSep, dSep] = intlNumSeps(lang, nu);
		let n = Number(v);
		if (!isFinite(n))
			return [{ type: isNaN(n) ? 'nan' : 'infinity',
				value: isNaN(n) ? 'NaN' : (n < 0 ? '-∞' : '∞') }];
		const neg = n < 0 || Object.is(n, -0);
		n = Math.abs(n);
		if (o.style === 'percent')
			n *= 100;
		let suffix = '';
		if (o.notation === 'compact') {
			const units = lang === 'fa'
				? [[1e12, ' تریلیون'], [1e9, ' میلیارد'], [1e6, ' میلیون'], [1e3, ' هزار']]
				: [[1e12, 'T'], [1e9, 'B'], [1e6, 'M'], [1e3, 'K']];
			for (const [lim, sym] of units) {
				if (n >= lim) { n /= lim; suffix = sym; break; }
			}
		}
		const cur = o.style === 'currency';
		let min = o.minimumFractionDigits, max = o.maximumFractionDigits;
		if (min === undefined)
			min = cur ? (/^(IRR|IRT|JPY|KRW)$/.test(o.currency) ? 0 : 2) : 0;
		if (max === undefined)
			max = cur ? Math.max(min, /^(IRR|IRT|JPY|KRW)$/.test(o.currency) ? 0 : 2)
				: suffix ? (n < 10 ? 1 : 0) : o.style === 'percent' ? 0 : 3;
		if (max < min) max = min;
		let s = n.toFixed(Math.min(20, Math.max(0, max)));
		if (max > min && s.includes('.')) {
			s = s.replace(/0+$/, '');
			const d = s.split('.')[1] || '';
			s = s.replace(/\.$/, '');
			if (d.length < min)
				s = (s.includes('.') ? s : s + '.') + '0'.repeat(min - d.length);
		}
		let [ip, fp] = s.split('.');
		if (o.minimumIntegerDigits)
			ip = ip.padStart(o.minimumIntegerDigits, '0');
		const parts = [];
		if (neg) parts.push({ type: 'minusSign', value: '-' });
		const curSyms = {
			USD: '$', EUR: '€', GBP: '£', JPY: '¥', CNY: '¥', CHF: 'CHF\u00a0',
			RUB: '₽', TRY: '₺', IRR: lang === 'fa' ? 'ریال' : 'IRR\u00a0',
			IRT: lang === 'fa' ? 'تومان' : 'IRT\u00a0',
			AED: lang === 'fa' || lang === 'ar' ? 'درهم' : 'AED\u00a0',
			SAR: lang === 'fa' || lang === 'ar' ? 'ریال' : 'SAR\u00a0',
		};
		const curSym = cur ? (curSyms[o.currency] || (o.currency ? o.currency + '\u00a0' : '')) : '';
		const curAfter = cur && (lang === 'fa' || lang === 'ar' || lang === 'de' || lang === 'fr' || lang === 'ru');
		if (cur && !curAfter)
			parts.push({ type: 'currency', value: curSym });
		const grouped = o.useGrouping !== false ? intlGroup(ip, gSep) : ip;
		const segs = grouped.split(gSep);
		for (let i = 0; i < segs.length; i++) {
			if (i) parts.push({ type: 'group', value: gSep });
			parts.push({ type: 'integer', value: intlTranslit(segs[i], nu) });
		}
		if (fp) {
			parts.push({ type: 'decimal', value: dSep });
			parts.push({ type: 'fraction', value: intlTranslit(fp, nu) });
		}
		if (suffix) parts.push({ type: 'compact', value: suffix });
		if (cur && curAfter) {
			parts.push({ type: 'literal', value: '\u00a0' });
			parts.push({ type: 'currency', value: curSym.trim() });
		} else if (o.style === 'percent') {
			parts.push({ type: 'percentSign', value: lang === 'fa' || lang === 'ar' ? '٪' : '%' });
		} else if (o.style === 'unit' && o.unit) {
			parts.push({ type: 'literal', value: ' ' });
			parts.push({ type: 'unit', value: o.unit });
		}
		return parts;
	}
	format(v) { return this._parts(v).map((p) => p.value).join(''); }
	formatToParts(v) { return this._parts(v); }
	resolvedOptions() {
		return Object.assign({ locale: this._l, numberingSystem: this._nu,
			style: 'decimal', minimumFractionDigits: 0,
			maximumFractionDigits: 3, useGrouping: true }, this._o);
	}
	static supportedLocalesOf(l) { return [].concat(l || []); }
}

const intlTZ = () => {
	const m = -new Date().getTimezoneOffset();
	if (!m) return 'UTC';
	if (m === 210) return 'Asia/Tehran';
	const a = Math.abs(m);
	return a % 60 ? 'UTC' : 'Etc/GMT' + (m < 0 ? '+' : '-') + a / 60;
};

class IntlDateTimeFormat {
	constructor(locales, o) {
		this._p = intlParseLocale(locales);
		this._l = this._p.raw;
		this._o = Object.assign({}, o);
		const reqCal = (this._o.calendar || this._p.calendar || '').toLowerCase();
		this._cal = (reqCal === 'persian' || reqCal === 'gregory' || reqCal === 'iso8601')
			? reqCal : (this._p.lang === 'fa' ? 'persian' : 'gregory');
		const reqNu = (this._o.numberingSystem || '').toLowerCase();
		this._nu = INTL_DIGITS[reqNu] ? reqNu : intlDefaultNu(this._p);
	}
	_parts(d) {
		const o = this._o, lang = this._p.lang, cal = this._cal, nu = this._nu;
		const orig = d === undefined ? new Date() : new Date(d);
		if (isNaN(orig))
			throw new RangeError('Invalid time value');
		const tzOff = _tzOffsetMinutes(o.timeZone);
		let gy, gm, gd, wdIdx, hr24, miVal, seVal;
		if (tzOff !== null) {
			const adj = new Date(orig.getTime() + tzOff * 60000);
			gy = adj.getUTCFullYear(); gm = adj.getUTCMonth() + 1; gd = adj.getUTCDate();
			wdIdx = adj.getUTCDay(); hr24 = adj.getUTCHours(); miVal = adj.getUTCMinutes(); seVal = adj.getUTCSeconds();
		} else {
			gy = orig.getFullYear(); gm = orig.getMonth() + 1; gd = orig.getDate();
			wdIdx = orig.getDay(); hr24 = orig.getHours(); miVal = orig.getMinutes(); seVal = orig.getSeconds();
		}
		let yrVal = gy, moVal = gm, dyVal = gd;
		if (cal === 'persian')
			[yrVal, moVal, dyVal] = _gregToJalali(gy, gm, gd);
		const tr = (s) => intlTranslit(String(s), nu);
		const p2 = (n) => tr(String(n).padStart(2, '0'));
		const some = ['weekday', 'year', 'month', 'day', 'hour', 'minute',
			'second', 'dateStyle', 'timeStyle'].some((k) => k in o);
		const ds = o.dateStyle, ts = o.timeStyle;
		const out = [];
		const mon = ds === 'full' || ds === 'long' ? 'long' :
			ds === 'medium' ? 'short' : ds === 'short' ? 'numeric' :
			o.month || (!some ? 'numeric' : null);
		const wd = ds === 'full' ? 'long' : o.weekday;
		const yr = ds ? (ds === 'short' ? '2-digit' : 'numeric') :
			o.year || (!some ? 'numeric' : null);
		const day = ds ? 'numeric' : o.day || (!some ? 'numeric' : null);
		const word = mon === 'long' || mon === 'short' || mon === 'narrow';
		const months = cal === 'persian'
			? (INTL_MONTHS_PERSIAN[lang] || INTL_MONTHS_PERSIAN.en)
			: (INTL_MONTHS_GREG[lang] || INTL_MONTHS_GREG.en);
		const days = INTL_DAYS_LOC[lang] || INTL_DAYS_LOC.en;
		const mName = months[moVal - 1] || '';
		const M = () => mon === 'long' ? mName :
			mon === 'short' ? (lang === 'fa' || lang === 'ar' ? mName : mName.slice(0, 3)) :
			mon === 'narrow' ? mName[0] :
			mon === '2-digit' ? p2(moVal) : tr(moVal);
		const Y = () => yr === '2-digit' ? p2(yrVal % 100) : tr(yrVal);
		const D = () => day === '2-digit' ? p2(dyVal) : tr(dyVal);
		if (wd) {
			const dn = days[wdIdx] || '';
			out.push({ type: 'weekday', value: wd === 'long' ? dn :
				(lang === 'fa' || lang === 'ar' ? dn : dn.slice(0, wd === 'narrow' ? 1 : 3)) });
		}
		const date = [];
		if (word) {
			if (lang === 'fa' || lang === 'ar' || lang === 'de' || lang === 'fr' || lang === 'es' || lang === 'ru' || lang === 'tr') {
				if (day) date.push({ type: 'day', value: D() });
				if (mon) {
					if (date.length) date.push({ type: 'literal', value: ' ' });
					date.push({ type: 'month', value: M() });
				}
				if (yr) {
					if (date.length) date.push({ type: 'literal', value: ' ' });
					date.push({ type: 'year', value: Y() });
				}
			} else {
				if (mon) date.push({ type: 'month', value: M() });
				if (day) date.push({ type: 'literal', value: ' ' }, { type: 'day', value: D() });
				if (yr) date.push({ type: 'literal', value: day ? ', ' : ' ' }, { type: 'year', value: Y() });
			}
		} else {
			const order = cal === 'persian' || lang === 'fa'
				? [['year', yr && Y()], ['month', mon && M()], ['day', day && D()]]
				: (lang === 'de' || lang === 'fr' || lang === 'es' || lang === 'ru' || lang === 'tr' || lang === 'ar')
				? [['day', day && D()], ['month', mon && M()], ['year', yr && Y()]]
				: [['month', mon && M()], ['day', day && D()], ['year', yr && Y()]];
			const sep = (lang === 'de' || lang === 'ru' || lang === 'tr') ? '.' : '/';
			for (const [k, v] of order) {
				if (v) {
					if (date.length) date.push({ type: 'literal', value: sep });
					date.push({ type: k, value: v });
				}
			}
		}
		if (date.length) {
			if (out.length) out.push({ type: 'literal', value: lang === 'fa' || lang === 'ar' ? '، ' : ', ' });
			out.push(...date);
		}
		const hr = ts ? 'numeric' : o.hour, mi = ts ? '2-digit' : o.minute;
		const se = ts ? (ts === 'short' ? null : '2-digit') : o.second;
		if (hr || mi || se) {
			const h12 = o.hour12 !== undefined ? o.hour12 :
				o.hourCycle ? /^h1/.test(o.hourCycle) : (lang === 'en');
			let h = hr24;
			const pm = h >= 12;
			if (out.length) out.push({ type: 'literal', value: lang === 'fa' || lang === 'ar' ? '، ' : ', ' });
			if (h12) h = h % 12 || 12;
			const time = [];
			if (hr) time.push({ type: 'hour', value: hr === '2-digit' || !h12 ? p2(h) : tr(h) });
			if (mi) time.push({ type: 'minute', value: p2(miVal) });
			if (se) time.push({ type: 'second', value: p2(seVal) });
			time.forEach((x, i) => {
				if (i) out.push({ type: 'literal', value: ':' });
				out.push(x);
			});
			if (h12 && hr) {
				const dp = lang === 'fa' ? (pm ? 'بعدازظهر' : 'قبل‌ازظهر')
					: lang === 'ar' ? (pm ? 'م' : 'ص') : (pm ? 'PM' : 'AM');
				out.push({ type: 'literal', value: ' ' }, { type: 'dayPeriod', value: dp });
			}
			if (o.timeZoneName) {
				const effOff = tzOff !== null ? tzOff : -orig.getTimezoneOffset();
				let tzLabel = 'UTC';
				if (effOff !== 0) {
					const sign = effOff > 0 ? '+' : '-';
					const a = Math.abs(effOff);
					const hh = String(Math.floor(a / 60)).padStart(2, '0');
					const mm = String(a % 60).padStart(2, '0');
					tzLabel = 'GMT' + sign + hh + (a % 60 ? ':' + mm : '');
				}
				out.push({ type: 'literal', value: ' ' }, { type: 'timeZoneName', value: tzLabel });
			}
		}
		return out;
	}
	format(d) { return this._parts(d).map((p) => p.value).join(''); }
	formatToParts(d) { return this._parts(d); }
	formatRange(a, b) { return this.format(a) + ' – ' + this.format(b); }
	resolvedOptions() {
		return Object.assign({ locale: this._l, calendar: this._cal,
			numberingSystem: this._nu, timeZone: this._o.timeZone ||
			intlTZ() }, this._o);
	}
	static supportedLocalesOf(l) { return [].concat(l || []); }
}

const _FA_ORDER = 'آابپتثجچحخدذرزژسشصضطظعغفقکگلمنوهی';
const _FA_MAP = new Map();
for (let i = 0; i < _FA_ORDER.length; i++) _FA_MAP.set(_FA_ORDER[i], i + 1);
_FA_MAP.set('أ', 2); _FA_MAP.set('إ', 2); _FA_MAP.set('ا', 2);
_FA_MAP.set('ك', _FA_MAP.get('ک')); _FA_MAP.set('ي', _FA_MAP.get('ی'));
_FA_MAP.set('ئ', _FA_MAP.get('ی')); _FA_MAP.set('ة', _FA_MAP.get('ه'));
_FA_MAP.set('ؤ', _FA_MAP.get('و'));

class IntlCollator {
	constructor(locales, o) {
		this._p = intlParseLocale(locales);
		this._l = this._p.raw;
		this._o = Object.assign({}, o);
		const isFa = this._p.lang === 'fa';
		const base = (x) => x.normalize('NFD').replace(/\p{M}/gu, '')
			.toLowerCase();
		const cmp = (x, y) => {
			if (isFa) {
				const n = Math.min(x.length, y.length);
				for (let i = 0; i < n; i++) {
					if (x[i] === y[i]) continue;
					const a = _FA_MAP.get(x[i]), b = _FA_MAP.get(y[i]);
					if (a && b && a !== b) return a < b ? -1 : 1;
					if (a && b) continue;
					return x[i] < y[i] ? -1 : 1;
				}
				return x.length < y.length ? -1 : x.length > y.length ? 1 : 0;
			}
			return x < y ? -1 : x > y ? 1 : 0;
		};
		const text = (x, y) => {
			const s = this._o.sensitivity;
			return cmp(base(x), base(y)) || (s === 'base' ? 0 :
				cmp(x.toLowerCase(), y.toLowerCase()) ||
				(s === 'accent' ? 0 : -cmp(x, y)));
		};
		this.compare = (a, b) => {
			const x = String(a), y = String(b);
			if (!this._o.numeric)
				return text(x, y);
			const ra = x.match(/\d+|\D+/g) || [];
			const rb = y.match(/\d+|\D+/g) || [];
			for (let i = 0; i < ra.length && i < rb.length; i++) {
				const c = /^\d/.test(ra[i]) && /^\d/.test(rb[i]) ?
					Math.sign(Number(ra[i]) - Number(rb[i])) :
					text(ra[i], rb[i]);
				if (c) return c;
			}
			return Math.sign(ra.length - rb.length);
		};
	}
	resolvedOptions() {
		return Object.assign({ locale: this._l, usage: 'sort',
			sensitivity: 'variant' }, this._o);
	}
	static supportedLocalesOf(l) { return [].concat(l || []); }
}

class IntlPluralRules {
	constructor(locales, o) {
		this._p = intlParseLocale(locales);
		this._l = this._p.raw;
		this._o = Object.assign({}, o);
	}
	select(n) {
		n = Math.abs(Number(n));
		const lang = this._p.lang;
		if (this._o.type === 'ordinal') {
			if (lang === 'fa' || lang === 'ar' || lang === 'de' || lang === 'fr' || lang === 'tr')
				return 'other';
			const a = n % 10, b = n % 100;
			return a === 1 && b !== 11 ? 'one' : a === 2 && b !== 12 ?
				'two' : a === 3 && b !== 13 ? 'few' : 'other';
		}
		if (lang === 'fa' || lang === 'fr') return (n === 0 || n === 1) ? 'one' : 'other';
		if (lang === 'ar') {
			if (n === 0) return 'zero';
			if (n === 1) return 'one';
			if (n === 2) return 'two';
			const m = n % 100;
			if (m >= 3 && m <= 10) return 'few';
			if (m >= 11 && m <= 99) return 'many';
			return 'other';
		}
		if (lang === 'ru') {
			const m10 = n % 10, m100 = n % 100;
			if (m10 === 1 && m100 !== 11) return 'one';
			if (m10 >= 2 && m10 <= 4 && (m100 < 12 || m100 > 14)) return 'few';
			return 'many';
		}
		return n === 1 ? 'one' : 'other';
	}
	resolvedOptions() {
		return Object.assign({ locale: this._l, type: 'cardinal' }, this._o);
	}
	static supportedLocalesOf(l) { return [].concat(l || []); }
}

const INTL_RTF_LOC = {
	fa: { second: 'ثانیه', minute: 'دقیقه', hour: 'ساعت', day: 'روز',
		week: 'هفته', month: 'ماه', quarter: 'فصل', year: 'سال',
		today: 'امروز', yesterday: 'دیروز', tomorrow: 'فردا',
		past: (n, u) => n + ' ' + u + ' پیش', future: (n, u) => n + ' ' + u + ' بعد' },
	ar: { second: 'ثانية', minute: 'دقيقة', hour: 'ساعة', day: 'يوم',
		week: 'أسبوع', month: 'شهر', quarter: 'ربع سنة', year: 'سنة',
		today: 'اليوم', yesterday: 'أمس', tomorrow: 'غدًا',
		past: (n, u) => 'قبل ' + n + ' ' + u, future: (n, u) => 'خلال ' + n + ' ' + u },
	de: { second: 'Sekunde', minute: 'Minute', hour: 'Stunde', day: 'Tag',
		week: 'Woche', month: 'Monat', quarter: 'Quartal', year: 'Jahr',
		today: 'heute', yesterday: 'gestern', tomorrow: 'morgen',
		past: (n, u) => 'vor ' + n + ' ' + u, future: (n, u) => 'in ' + n + ' ' + u },
	fr: { second: 'seconde', minute: 'minute', hour: 'heure', day: 'jour',
		week: 'semaine', month: 'mois', quarter: 'trimestre', year: 'an',
		today: "aujourd'hui", yesterday: 'hier', tomorrow: 'demain',
		past: (n, u) => 'il y a ' + n + ' ' + u, future: (n, u) => 'dans ' + n + ' ' + u },
};

class IntlRelativeTimeFormat {
	constructor(locales, o) {
		this._p = intlParseLocale(locales);
		this._l = this._p.raw;
		this._o = Object.assign({}, o);
		this._nu = intlDefaultNu(this._p);
	}
	format(v, unit) {
		const u = String(unit).replace(/s$/, ''), a = Math.abs(v);
		const loc = INTL_RTF_LOC[this._p.lang];
		const past = v < 0 || Object.is(v, -0);
		if (loc) {
			if (this._o.numeric === 'auto' && u === 'day' && a <= 1)
				return v === 0 ? loc.today : past ? loc.yesterday : loc.tomorrow;
			const num = intlTranslit(intlGroup(String(a), intlNumSeps(this._p.lang, this._nu)[0]), this._nu);
			const uname = loc[u] || u;
			return past ? loc.past(num, uname) : loc.future(num, uname);
		}
		if (this._o.numeric === 'auto' && u === 'day' && a <= 1)
			return v === 0 ? 'today' : past ? 'yesterday' : 'tomorrow';
		const s = intlGroup(String(a)) + ' ' + u + (a === 1 ? '' : 's');
		return past ? s + ' ago' : 'in ' + s;
	}
	formatToParts(v, unit) {
		return [{ type: 'literal', value: this.format(v, unit) }];
	}
	resolvedOptions() {
		return Object.assign({ locale: this._l, style: 'long',
			numeric: 'always', numberingSystem: this._nu }, this._o);
	}
	static supportedLocalesOf(l) { return [].concat(l || []); }
}

const INTL_LIST_WORDS = {
	en: ['and', 'or', ', '],
	fa: ['و', 'یا', '، '],
	ar: ['و', 'أو', '، '],
	de: ['und', 'oder', ', '],
	fr: ['et', 'ou', ', '],
	es: ['y', 'o', ', '],
	ru: ['и', 'или', ', '],
	tr: ['ve', 'veya', ', '],
};

class IntlListFormat {
	constructor(locales, o) {
		this._p = intlParseLocale(locales);
		this._l = this._p.raw;
		this._o = Object.assign({}, o);
	}
	format(list) {
		const a = [...list].map(String);
		const [andW, orW, sep] = INTL_LIST_WORDS[this._p.lang] || INTL_LIST_WORDS.en;
		const w = this._o.type === 'disjunction' ? orW : andW;
		if (this._o.type === 'unit')
			return a.join(sep);
		if (a.length < 3)
			return a.join(' ' + w + ' ');
		const tail = (this._p.lang === 'en' ? ', ' : ' ') + w + ' ';
		return a.slice(0, -1).join(sep) + tail + a[a.length - 1];
	}
	formatToParts(list) {
		return [{ type: 'literal', value: this.format(list) }];
	}
	resolvedOptions() {
		return Object.assign({ locale: this._l, type: 'conjunction',
			style: 'long' }, this._o);
	}
	static supportedLocalesOf(l) { return [].concat(l || []); }
}

class IntlSegmenter {
	constructor(locales, o) {
		this._l = intlLocale(locales);
		this._o = Object.assign({ granularity: 'grapheme' }, o);
	}
	segment(str) {
		const s = String(str), gr = this._o.granularity, out = [];
		const re = gr === 'word' ? /[\p{L}\p{N}_'’]+|\s+|[^\p{L}\p{N}_\s]/gu :
			gr === 'sentence' ? /[^.!?؟]+[.!?؟]*\s*/g :
			/\P{M}\p{M}*/gu;
		let m;
		while ((m = re.exec(s)))
			out.push({ segment: m[0], index: m.index, input: s,
				isWordLike: gr === 'word' ? /[\p{L}\p{N}]/u.test(m[0]) :
				undefined });
		out.containing = (i) => out.find((x) => i >= x.index &&
			i < x.index + x.segment.length);
		return out;
	}
	resolvedOptions() {
		return Object.assign({ locale: this._l }, this._o);
	}
	static supportedLocalesOf(l) { return [].concat(l || []); }
}

const INTL_LANG_NAMES = {
	en: { en: 'English', fa: 'Persian', ar: 'Arabic', de: 'German', fr: 'French', es: 'Spanish', ru: 'Russian', tr: 'Turkish' },
	fa: { en: 'انگلیسی', fa: 'فارسی', ar: 'عربی', de: 'آلمانی', fr: 'فرانسوی', es: 'اسپانیایی', ru: 'روسی', tr: 'ترکی' },
};
class IntlDisplayNames {
	constructor(locales, o) {
		this._p = intlParseLocale(locales);
		this._l = this._p.raw;
		this._o = Object.assign({}, o);
	}
	of(code) {
		const c = String(code);
		if (this._o.type === 'language') {
			const tbl = INTL_LANG_NAMES[this._p.lang] || INTL_LANG_NAMES.en;
			const base = c.split(/[-_]/)[0].toLowerCase();
			if (tbl[base]) return tbl[base];
		}
		return c;
	}
	resolvedOptions() {
		return Object.assign({ locale: this._l }, this._o);
	}
	static supportedLocalesOf(l) { return [].concat(l || []); }
}

class IntlLocale {
	constructor(tag, o) {
		const p = intlParseLocale(tag);
		this.language = (o && o.language) || p.language || p.lang;
		this.region = (o && o.region) || p.region;
		this.script = (o && o.script) || p.script;
		this.calendar = (o && o.calendar) || p.calendar;
		this.numberingSystem = (o && o.numberingSystem) || p.numberingSystem;
		this.baseName = [this.language, this.script, this.region]
			.filter(Boolean).join('-');
	}
	toString() { return this.baseName; }
	maximize() { return this; }
	minimize() { return this; }
}

if (typeof g.Intl === 'undefined') {
	const callable = (C) => new Proxy(C, {
		apply: (t, th, a) => new t(...a) });
	Object.defineProperty(g, 'Intl', { value: {
		NumberFormat: callable(IntlNumberFormat),
		DateTimeFormat: callable(IntlDateTimeFormat),
		Collator: callable(IntlCollator),
		PluralRules: IntlPluralRules,
		RelativeTimeFormat: IntlRelativeTimeFormat,
		ListFormat: IntlListFormat, Segmenter: IntlSegmenter,
		DisplayNames: IntlDisplayNames, Locale: IntlLocale,
		getCanonicalLocales: (l) => [].concat(l || []).map(intlLocale),
		supportedValuesOf: (k) => {
			if (k === 'calendar') return ['gregory', 'iso8601', 'persian'];
			if (k === 'numberingSystem') return ['arab', 'arabext', 'latn'];
			if (k === 'timeZone') return Object.keys(INTL_TZ_OFFSETS);
			if (k === 'currency') return ['AED', 'CHF', 'CNY', 'EUR', 'GBP', 'IRR', 'IRT', 'JPY', 'RUB', 'SAR', 'TRY', 'USD'];
			return [];
		},
		[Symbol.toStringTag]: 'Intl',
	}, writable: true, configurable: true });
	/* the toLocale methods through it: the locale argument and the
	 * options were ignored */
	const def = (o, k, f) => Object.defineProperty(o, k, { value: f,
		writable: true, configurable: true });
	def(Number.prototype, 'toLocaleString', function (l, o) {
		return new IntlNumberFormat(l, o).format(this);
	});
	def(Date.prototype, 'toLocaleDateString', function (l, o) {
		return new IntlDateTimeFormat(l, o && Object.keys(o).length ? o :
			{ year: 'numeric', month: 'numeric', day: 'numeric' })
			.format(this);
	});
	def(Date.prototype, 'toLocaleTimeString', function (l, o) {
		const tz = o && o.timeZone ? { timeZone: o.timeZone } : {};
		return new IntlDateTimeFormat(l, o && Object.keys(o).some((k) =>
			k !== 'timeZone') ? o : Object.assign({ hour: 'numeric',
			minute: '2-digit', second: '2-digit' }, tz)).format(this);
	});
	def(Date.prototype, 'toLocaleString', function (l, o) {
		const tz = o && o.timeZone ? { timeZone: o.timeZone } : {};
		return new IntlDateTimeFormat(l, o && Object.keys(o).some((k) =>
			k !== 'timeZone') ? o : Object.assign({ year: 'numeric',
			month: 'numeric', day: 'numeric', hour: 'numeric',
			minute: '2-digit', second: '2-digit' }, tz)).format(this);
	});
	def(String.prototype, 'localeCompare', function (that, l, o) {
		return new IntlCollator(l, o).compare(String(this), String(that));
	});
	def(Array.prototype, 'toLocaleString', function () {
		return this.map((x) => x == null ? '' : x.toLocaleString()).join(',');
	});
}

/* Cookie Store API over document.cookie: what pages call, with no
 * change events */
function cookieList(name) {
	const s = api.cookie() || '';
	const l = s ? s.split(/;\s*/).map((c) => {
		const i = c.indexOf('=');
		return i < 0 ? { name: '', value: c } :
			{ name: c.slice(0, i), value: c.slice(i + 1) };
	}) : [];
	return name === undefined ? l : l.filter((c) => c.name === name);
}
const cookieName = (o) => o === undefined ? undefined :
	String(o && typeof o === 'object' ? o.name : o);
const cookieStore = {
	async get(o) { return cookieList(cookieName(o))[0] || null; },
	async getAll(o) { return cookieList(cookieName(o)); },
	async set(n, v) {
		const o = n && typeof n === 'object' ? n :
			{ name: n, value: v };
		let s = `${o.name}=${o.value}; path=${o.path || '/'}`;
		if (o.expires != null)
			s += '; expires=' + new Date(o.expires).toUTCString();
		if (o.domain)
			s += '; domain=' + o.domain;
		api.cookie(s);
	},
	delete(o) {
		o = o && typeof o === 'object' ? o : { name: o };
		return this.set(Object.assign({}, o,
			{ value: '', expires: 0 }));
	},
	addEventListener() {},
	removeEventListener() {},
	onchange: null
};

/* Globals */

/* BroadcastChannel (in-context pub-sub) */
function _bindOn(proto, names) {
for (const name of names) {
const k = '_on_' + name;
Object.defineProperty(proto, 'on' + name, {
get() { return this[k] || null; },
set(fn) {
if (this[k]) this.removeEventListener(name, this[k]);
this[k] = typeof fn === 'function' ? fn : null;
if (this[k]) this.addEventListener(name, this[k]);
},
configurable: true,
});
}
}

class DOMStringList extends Array {
contains(s) { return this.includes(String(s)); }
item(i) { return (i >= 0 && i < this.length) ? this[i] : null; }
}

const _bcChannels = new Map();
let _bcNextId = 0;
class BroadcastChannel extends EventTarget {
	constructor(name) {
		super();
		this.name = String(name);
		this._id = ++_bcNextId;
		this._closed = false;
		let set = _bcChannels.get(this.name);
		if (!set) {
			set = new Set();
			_bcChannels.set(this.name, set);
		}
		set.add(this);
	}
	postMessage(data) {
		if (this._closed)
			throw new DOMException('BroadcastChannel is closed', 'InvalidStateError');
		const enc = encodeTransferData(data, null);
		const set = _bcChannels.get(this.name);
		if (set && set.size > 1) {
			const cloned = decodeTransferData(api.cloneValue(enc), null);
			const orig = (typeof location !== 'undefined' && location.origin) || '';
			for (const peer of set) {
				if (peer === this || peer._closed) continue;
				addTimer(() => {
					if (peer._closed) return;
					dispatch(peer, new MessageEvent('message', { data: cloned, origin: orig }));
				}, 0, [], false);
			}
		}
		if (api.bcPost) {
			try { api.bcPost(this.name, this._id, enc); } catch (_) {}
		}
	}
	close() {
		if (this._closed) return;
		this._closed = true;
		const set = _bcChannels.get(this.name);
		if (set) {
			set.delete(this);
			if (!set.size) _bcChannels.delete(this.name);
		}
	}
}
_bindOn(BroadcastChannel.prototype, ['message', 'messageerror']);
api.bcEvent = function (chan, senderId, raw) {
	const set = _bcChannels.get(String(chan));
	if (!set || !set.size) return;
	const data = decodeTransferData(raw, null);
	const orig = (typeof location !== 'undefined' && location.origin) || '';
	for (const peer of Array.from(set)) {
		if (peer._closed) continue;
		dispatch(peer, new MessageEvent('message', { data, origin: orig }));
	}
};

/* Persistent & cross-worker IndexedDB backed by C pstore */
function _idbClone(v) {
	if (v === undefined || v === null || typeof v !== 'object') return v;
	try { return decodeTransferData(api.cloneValue(encodeTransferData(v, null)), null); } catch (_) {}
	if (v instanceof Date) return new Date(v.getTime());
	if (v instanceof Uint8Array) return new Uint8Array(v);
	if (v instanceof ArrayBuffer) return v.slice(0);
	if (ArrayBuffer.isView(v)) return new v.constructor(v.buffer.slice(v.byteOffset, v.byteOffset + v.byteLength));
	if (Array.isArray(v)) return v.map(_idbClone);
	const o = {};
	for (const k of Object.keys(v)) o[k] = _idbClone(v[k]);
	return o;
}
function _idbKeyType(k) {
	if (typeof k === 'number') return 0;
	if (k instanceof Date) return 1;
	if (typeof k === 'string') return 2;
	if (k instanceof ArrayBuffer || ArrayBuffer.isView(k)) return 3;
	if (Array.isArray(k)) return 4;
	return 5;
}
function _idbBytesOf(k) {
	if (k instanceof Uint8Array) return k;
	if (k instanceof ArrayBuffer) return new Uint8Array(k);
	if (ArrayBuffer.isView(k)) return new Uint8Array(k.buffer, k.byteOffset, k.byteLength);
	return null;
}
function _idbKey(k) {
	if (Array.isArray(k)) return 'a:' + JSON.stringify(k.map(_idbKey));
	if (k instanceof Date) return 'd:' + k.getTime();
	const b = _idbBytesOf(k);
	if (b) {
		let h = 'b:';
		for (let i = 0; i < b.length; i++) h += b[i].toString(16).padStart(2, '0');
		return h;
	}
	return typeof k + ':' + String(k);
}
function _idbCmp(a, b) {
	const ta = _idbKeyType(a), tb = _idbKeyType(b);
	if (ta !== tb) return ta < tb ? -1 : 1;
	if (ta === 0) return a < b ? -1 : a > b ? 1 : 0;
	if (ta === 1) { const da = a.getTime(), db = b.getTime(); return da < db ? -1 : da > db ? 1 : 0; }
	if (ta === 2) return a < b ? -1 : a > b ? 1 : 0;
	if (ta === 3) {
		const ba = _idbBytesOf(a), bb = _idbBytesOf(b);
		const n = Math.min(ba.length, bb.length);
		for (let i = 0; i < n; i++) if (ba[i] !== bb[i]) return ba[i] < bb[i] ? -1 : 1;
		return ba.length < bb.length ? -1 : ba.length > bb.length ? 1 : 0;
	}
	if (ta === 4) {
		const n = Math.min(a.length, b.length);
		for (let i = 0; i < n; i++) { const c = _idbCmp(a[i], b[i]); if (c !== 0) return c; }
		return a.length < b.length ? -1 : a.length > b.length ? 1 : 0;
	}
	const ka = _idbKey(a), kb = _idbKey(b);
	return ka < kb ? -1 : ka > kb ? 1 : 0;
}
function _idbInRange(k, r) {
	if (r === undefined || r === null) return true;
	if (!(r instanceof IDBKeyRange)) return _idbCmp(k, r) === 0;
	if (r.lower !== undefined) {
		const c = _idbCmp(k, r.lower);
		if (c < 0 || (c === 0 && r.lowerOpen)) return false;
	}
	if (r.upper !== undefined) {
		const c = _idbCmp(k, r.upper);
		if (c > 0 || (c === 0 && r.upperOpen)) return false;
	}
	return true;
}
function _idbReadPath(val, kp) {
	if (kp === null || kp === undefined || kp === '') return undefined;
	if (Array.isArray(kp)) {
		const out = [];
		for (const p of kp) {
			const v = _idbReadPath(val, p);
			if (v === undefined) return undefined;
			out.push(v);
		}
		return out;
	}
	if (!val || typeof val !== 'object') return undefined;
	let cur = val;
	for (const p of String(kp).split('.')) {
		if (!cur || typeof cur !== 'object') return undefined;
		cur = cur[p];
	}
	return cur;
}

class IDBKeyRange {
	constructor(lower, upper, lowerOpen, upperOpen) {
		this.lower = lower;
		this.upper = upper;
		this.lowerOpen = !!lowerOpen;
		this.upperOpen = !!upperOpen;
	}
	includes(k) { return _idbInRange(k, this); }
	static only(v) { return new IDBKeyRange(v, v, false, false); }
	static lowerBound(v, open) { return new IDBKeyRange(v, undefined, !!open, true); }
	static upperBound(v, open) { return new IDBKeyRange(undefined, v, true, !!open); }
	static bound(l, u, lo, uo) { return new IDBKeyRange(l, u, !!lo, !!uo); }
}

class IDBRequest extends EventTarget {
	constructor(source, tx) {
		super();
		this.source = source || null;
		this.transaction = tx || null;
		this.result = undefined;
		this.error = null;
		this.readyState = 'pending';
	}
	_resolve(val) {
		this.result = val;
		this.readyState = 'done';
		addTimer(() => dispatch(this, new Event('success')), 0, [], false);
	}
	_reject(err) {
		this.error = err instanceof Error ? err : new DOMException(String(err || 'IDBError'), 'AbortError');
		this.readyState = 'done';
		addTimer(() => dispatch(this, new Event('error')), 0, [], false);
	}
}
_bindOn(IDBRequest.prototype, ['success', 'error']);

class IDBOpenDBRequest extends IDBRequest {
	constructor(db) {
		super(null, null);
		this._db = db;
	}
}
_bindOn(IDBOpenDBRequest.prototype, ['upgradeneeded', 'blocked']);

function _idbSerializeMeta(db) {
	const stores = {};
	for (const [name, rec] of db._stores.entries()) {
		const idxs = [];
		for (const idx of rec.indexes.values())
			idxs.push({ name: idx.name, keyPath: idx.keyPath, opts: idx.opts || {} });
		stores[name] = {
			name: rec.name,
			keyPath: rec.keyPath,
			autoIncrement: !!rec.autoIncrement,
			seq: rec.seq || 0,
			indexes: idxs,
		};
	}
	return JSON.stringify({ name: db.name, version: db.version, stores });
}
function _idbSaveMeta(db) {
	if (api.idbMetaSave)
		api.idbMetaSave(db.name, _idbSerializeMeta(db));
}
function _idbLoadSchema(name) {
	if (!api.idbMetaLoad) return null;
	const raw = api.idbMetaLoad(name);
	if (!raw) return null;
	try { return JSON.parse(raw); } catch (_) { return null; }
}

class IDBObjectStore {
	constructor(name, tx, storeRec) {
		this.name = String(name);
		this.transaction = tx;
		this._db = tx.db;
		this._rec = storeRec;
		this.keyPath = storeRec.keyPath;
		this.autoIncrement = !!storeRec.autoIncrement;
		this.indexNames = new DOMStringList(...Array.from(storeRec.indexes.keys()));
	}
	_nextSeq() {
		const meta = _idbLoadSchema(this._db.name);
		if (meta && meta.stores && meta.stores[this.name] && meta.stores[this.name].seq > this._rec.seq)
			this._rec.seq = meta.stores[this.name].seq;
		this._rec.seq = (this._rec.seq || 0) + 1;
		_idbSaveMeta(this._db);
		return this._rec.seq;
	}
	_extractKey(val, key) {
		if (key !== undefined && key !== null) return key;
		if (this.keyPath !== null && this.keyPath !== undefined) {
			const v = _idbReadPath(val, this.keyPath);
			if (v !== undefined) return v;
		}
		if (this.autoIncrement) return this._nextSeq();
		return undefined;
	}
	_setKey(val, key) {
		if (typeof this.keyPath === 'string' && this.keyPath && val && typeof val === 'object' &&
		    !ArrayBuffer.isView(val) && !(val instanceof ArrayBuffer)) {
			const parts = this.keyPath.split('.');
			let cur = val;
			for (let i = 0; i < parts.length - 1; i++) {
				if (!cur[parts[i]] || typeof cur[parts[i]] !== 'object') cur[parts[i]] = {};
				cur = cur[parts[i]];
			}
			cur[parts[parts.length - 1]] = key;
		}
	}
	_req(fn) {
		const req = new IDBRequest(this, this.transaction);
		this.transaction._pending++;
		addTimer(() => {
			try {
				req.result = fn();
				req.readyState = 'done';
				dispatch(req, new Event('success'));
			} catch (e) {
				req.error = e instanceof Error ? e : new DOMException(String(e || 'IDBError'), 'AbortError');
				req.readyState = 'done';
				dispatch(req, new Event('error'));
			}
			this.transaction._finishOne();
		}, 0, [], false);
		return req;
	}
	_allRows(keysOnly) {
		const raw = api.idbAll(this._db.name, this.name, !!keysOnly);
		const out = [];
		for (const r of raw) {
			const k = decodeTransferData(r[1], null);
			const v = keysOnly ? undefined : decodeTransferData(r[2], null);
			out.push({ nkey: r[0], key: k, value: v });
		}
		out.sort((a, b) => _idbCmp(a.key, b.key));
		return out;
	}
	_putCore(val, key, overwrite) {
		let k = this._extractKey(val, key);
		if (k === undefined && this.autoIncrement) k = this._nextSeq();
		if (k === undefined || k === null) throw new DOMException('DataError', 'DataError');
		if (typeof k === 'number' && this.autoIncrement && k > (this._rec.seq || 0)) {
			this._rec.seq = Math.floor(k);
			_idbSaveMeta(this._db);
		}
		this._setKey(val, k);
		const nk = _idbKey(k);
		const kEnc = encodeTransferData(k, null);
		const vEnc = encodeTransferData(val, null);
		const rc = api.idbPut(this._db.name, this.name, nk, kEnc, vEnc, overwrite);
		if (rc === 0) throw new DOMException('Key already exists', 'ConstraintError');
		if (rc < 0) throw new DOMException('DataCloneError', 'DataCloneError');
		return _idbClone(k);
	}
	put(val, key) { return this._req(() => this._putCore(val, key, true)); }
	add(val, key) { return this._req(() => this._putCore(val, key, false)); }
	get(query) {
		return this._req(() => {
			if (query === undefined || query === null) return undefined;
			if (!(query instanceof IDBKeyRange)) {
				const hit = api.idbGet(this._db.name, this.name, _idbKey(query));
				return hit ? decodeTransferData(hit[1], null) : undefined;
			}
			for (const ent of this._allRows(false))
				if (_idbInRange(ent.key, query)) return ent.value;
			return undefined;
		});
	}
	getKey(query) {
		return this._req(() => {
			if (query === undefined || query === null) return undefined;
			if (!(query instanceof IDBKeyRange)) {
				const hit = api.idbGet(this._db.name, this.name, _idbKey(query));
				return hit ? decodeTransferData(hit[0], null) : undefined;
			}
			for (const ent of this._allRows(true))
				if (_idbInRange(ent.key, query)) return ent.key;
			return undefined;
		});
	}
	getAll(query, count) {
		return this._req(() => {
			const out = [];
			for (const ent of this._allRows(false)) {
				if (query !== undefined && query !== null && !_idbInRange(ent.key, query)) continue;
				out.push(ent.value);
				if (count && out.length >= count) break;
			}
			return out;
		});
	}
	getAllKeys(query, count) {
		return this._req(() => {
			const out = [];
			for (const ent of this._allRows(true)) {
				if (query !== undefined && query !== null && !_idbInRange(ent.key, query)) continue;
				out.push(ent.key);
				if (count && out.length >= count) break;
			}
			return out;
		});
	}
	delete(query) {
		return this._req(() => {
			if (query === undefined || query === null) return undefined;
			if (!(query instanceof IDBKeyRange)) {
				api.idbDel(this._db.name, this.name, _idbKey(query));
				return undefined;
			}
			for (const ent of this._allRows(true))
				if (_idbInRange(ent.key, query))
					api.idbDel(this._db.name, this.name, ent.nkey);
			return undefined;
		});
	}
	clear() {
		return this._req(() => {
			api.idbClear(this._db.name, this.name);
			return undefined;
		});
	}
	count(query) {
		return this._req(() => {
			if (query === undefined || query === null)
				return api.idbCount(this._db.name, this.name);
			let c = 0;
			for (const ent of this._allRows(true))
				if (_idbInRange(ent.key, query)) c++;
			return c;
		});
	}
	_runCursor(items, direction, keysOnly, source) {
		const req = new IDBRequest(source, this.transaction);
		const dir = direction || 'next';
		if (dir === 'prev' || dir === 'prevunique') items.reverse();
		const unique = (dir === 'nextunique' || dir === 'prevunique');
		const filtered = [];
		let lastKey = null, hasLast = false;
		for (const it of items) {
			if (unique && hasLast && _idbCmp(it.key, lastKey) === 0) continue;
			filtered.push(it);
			lastKey = it.key;
			hasLast = true;
		}
		let pos = 0;
		const store = this;
		this.transaction._pending++;
		const step = () => {
			if (pos >= filtered.length) {
				req.result = null;
				req.readyState = 'done';
				dispatch(req, new Event('success'));
				store.transaction._finishOne();
				return;
			}
			const ent = filtered[pos];
			const cur = {
				source,
				direction: dir,
				key: ent.key,
				primaryKey: ent.primaryKey !== undefined ? ent.primaryKey : ent.key,
				continue(k) {
					pos++;
					if (k !== undefined) {
						const rev = (dir === 'prev' || dir === 'prevunique');
						while (pos < filtered.length &&
						       (rev ? _idbCmp(filtered[pos].key, k) > 0 : _idbCmp(filtered[pos].key, k) < 0))
							pos++;
					}
					addTimer(step, 0, [], false);
				},
				advance(n) { pos += Math.max(1, n | 0); addTimer(step, 0, [], false); },
				delete() { return store.delete(cur.primaryKey); },
				update(v) { return store.put(v, cur.primaryKey); },
			};
			if (!keysOnly) cur.value = ent.value;
			req.result = cur;
			req.readyState = 'done';
			dispatch(req, new Event('success'));
		};
		addTimer(step, 0, [], false);
		return req;
	}
	openCursor(query, direction) {
		const items = this._allRows(false).filter((e) =>
			query === undefined || query === null || _idbInRange(e.key, query));
		return this._runCursor(items, direction, false, this);
	}
	openKeyCursor(query, direction) {
		const items = this._allRows(true).filter((e) =>
			query === undefined || query === null || _idbInRange(e.key, query));
		return this._runCursor(items, direction, true, this);
	}
	createIndex(name, keyPath, opts) {
		const n = String(name);
		this._rec.indexes.set(n, { name: n, keyPath, opts: opts || {} });
		this.indexNames = new DOMStringList(...Array.from(this._rec.indexes.keys()));
		_idbSaveMeta(this._db);
		return this.index(n);
	}
	deleteIndex(name) {
		this._rec.indexes.delete(String(name));
		this.indexNames = new DOMStringList(...Array.from(this._rec.indexes.keys()));
		_idbSaveMeta(this._db);
	}
	index(name) {
		const idx = this._rec.indexes.get(String(name));
		if (!idx) throw new DOMException('NotFoundError', 'NotFoundError');
		const store = this, kp = idx.keyPath, multi = !!(idx.opts && idx.opts.multiEntry);
		const scan = (query) => {
			const out = [];
			for (const ent of store._allRows(false)) {
				const fv = _idbReadPath(ent.value, kp);
				if (fv === undefined) continue;
				const ks = (multi && Array.isArray(fv)) ? fv : [fv];
				for (const ik of ks) {
					if (ik === undefined) continue;
					if (query !== undefined && query !== null && !_idbInRange(ik, query)) continue;
					out.push({ key: ik, primaryKey: ent.key, value: ent.value });
				}
			}
			out.sort((a, b) => _idbCmp(a.key, b.key) || _idbCmp(a.primaryKey, b.primaryKey));
			return out;
		};
		const apiIdx = {
			name: idx.name,
			objectStore: store,
			keyPath: kp,
			multiEntry: multi,
			unique: !!(idx.opts && idx.opts.unique),
			get: (k) => store._req(() => { const r = scan(k); return r.length ? r[0].value : undefined; }),
			getKey: (k) => store._req(() => { const r = scan(k); return r.length ? r[0].primaryKey : undefined; }),
			getAll: (k, cnt) => store._req(() => { const r = scan(k).map((x) => x.value); return cnt ? r.slice(0, cnt) : r; }),
			getAllKeys: (k, cnt) => store._req(() => { const r = scan(k).map((x) => x.primaryKey); return cnt ? r.slice(0, cnt) : r; }),
			count: (k) => store._req(() => scan(k).length),
			openCursor: (k, dir) => store._runCursor(scan(k), dir, false, apiIdx),
			openKeyCursor: (k, dir) => store._runCursor(scan(k), dir, true, apiIdx),
		};
		return apiIdx;
	}
}

class IDBTransaction extends EventTarget {
	constructor(db, names, mode) {
		super();
		this.db = db;
		this.mode = mode || 'readonly';
		this.objectStoreNames = new DOMStringList(...(Array.isArray(names) ? names : [names]).map(String));
		this.error = null;
		this._pending = 0;
		this._doneScheduled = false;
		this._aborted = false;
		this._onDone = null;
		addTimer(() => {
			if (!this._aborted && this._pending === 0 && !this._doneScheduled)
				this._complete();
		}, 0, [], false);
	}
	objectStore(name) {
		const s = String(name);
		const rec = this.db._stores.get(s);
		if (!rec) throw new DOMException('NotFoundError', 'NotFoundError');
		return new IDBObjectStore(s, this, rec);
	}
	commit() {}
	abort() {
		if (this._aborted || this._doneScheduled) return;
		this._aborted = true;
		this._doneScheduled = true;
		addTimer(() => {
			dispatch(this, new Event('abort'));
			if (this._onDone) this._onDone();
		}, 0, [], false);
	}
	_complete() {
		this._doneScheduled = true;
		addTimer(() => {
			dispatch(this, new Event('complete'));
			if (this._onDone) this._onDone();
		}, 0, [], false);
	}
	_finishOne() {
		if (this._pending > 0) this._pending--;
		if (this._pending === 0 && !this._doneScheduled && !this._aborted)
			this._complete();
	}
}
_bindOn(IDBTransaction.prototype, ['complete', 'error', 'abort']);

class IDBDatabase extends EventTarget {
	constructor(name, version) {
		super();
		this.name = String(name);
		this.version = version || 1;
		this._stores = new Map();
		this.objectStoreNames = new DOMStringList();
	}
	_loadFromSchema(schema) {
		this._stores.clear();
		if (schema && schema.stores) {
			for (const [sn, sr] of Object.entries(schema.stores)) {
				const idxMap = new Map();
				if (Array.isArray(sr.indexes)) {
					for (const ix of sr.indexes)
						idxMap.set(ix.name, { name: ix.name, keyPath: ix.keyPath, opts: ix.opts || {} });
				}
				this._stores.set(sn, {
					name: sn,
					keyPath: sr.keyPath !== undefined ? sr.keyPath : null,
					autoIncrement: !!sr.autoIncrement,
					seq: sr.seq || 0,
					indexes: idxMap,
				});
			}
		}
		this._syncNames();
	}
	_syncNames() {
		this.objectStoreNames = new DOMStringList(...Array.from(this._stores.keys()));
	}
	createObjectStore(name, opts) {
		const n = String(name);
		let rec = this._stores.get(n);
		if (!rec) {
			rec = {
				name: n,
				keyPath: opts && opts.keyPath !== undefined ? opts.keyPath : null,
				autoIncrement: !!(opts && opts.autoIncrement),
				seq: 0,
				indexes: new Map(),
			};
			this._stores.set(n, rec);
			this._syncNames();
			_idbSaveMeta(this);
		}
		return new IDBObjectStore(n, this._upgradeTx || new IDBTransaction(this, [n], 'versionchange'), rec);
	}
	deleteObjectStore(name) {
		const n = String(name);
		this._stores.delete(n);
		this._syncNames();
		if (api.idbClear) api.idbClear(this.name, n);
		_idbSaveMeta(this);
	}
	transaction(storeNames, mode) { return new IDBTransaction(this, storeNames, mode || 'readonly'); }
	close() {}
}
_bindOn(IDBDatabase.prototype, ['close', 'error', 'versionchange', 'abort']);

class IDBFactory {
	open(name, version) {
		const key = String(name);
		const req = new IDBOpenDBRequest(null);
		addTimer(() => {
			const schema = _idbLoadSchema(key);
			const oldVer = schema ? (schema.version || 1) : 0;
			const newVer = version !== undefined ? Math.max(1, Number(version) || 1) : (oldVer || 1);
			if (version !== undefined && newVer < oldVer) {
				req._reject(new DOMException('VersionError', 'VersionError'));
				return;
			}
			const db = new IDBDatabase(key, newVer);
			if (schema) db._loadFromSchema(schema);
			req._db = db;
			const needUpgrade = !schema || newVer > oldVer;
			if (needUpgrade) {
				_idbSaveMeta(db);
				const utx = new IDBTransaction(db, Array.from(db._stores.keys()), 'versionchange');
				db._upgradeTx = utx;
				req.result = db;
				req.transaction = utx;
				req.readyState = 'done';
				const uev = new Event('upgradeneeded');
				uev.oldVersion = oldVer;
				uev.newVersion = newVer;
				dispatch(req, uev);
				_idbSaveMeta(db);
				const finish = () => {
					db._upgradeTx = null;
					req.transaction = null;
					req._resolve(db);
				};
				if (utx._pending > 0 && !utx._doneScheduled) {
					utx._onDone = finish;
				} else {
					finish();
				}
			} else {
				req._resolve(db);
			}
		}, 0, [], false);
		return req;
	}
	deleteDatabase(name) {
		const key = String(name);
		const req = new IDBRequest(null, null);
		addTimer(() => {
			if (api.idbDeleteDb) api.idbDeleteDb(key);
			req._resolve(undefined);
		}, 0, [], false);
		return req;
	}
	databases() {
		const out = [];
		if (api.idbListDbs) {
			for (const raw of api.idbListDbs()) {
				try {
					const m = JSON.parse(raw);
					if (m && m.name) out.push({ name: m.name, version: m.version || 1 });
				} catch (_) {}
			}
		}
		return Promise.resolve(out);
	}
	cmp(a, b) { return _idbCmp(a, b); }
}
const indexedDB = new IDBFactory();

/* Persistent & cross-worker Cache API (Cache & CacheStorage) backed by C pstore */
function _cacheUrl(req, ignoreSearch) {
	const raw = (req && typeof req === 'object' && 'url' in req) ? String(req.url) : String(req);
	let base = (typeof location !== 'undefined' && location.href) ? location.href : href;
	if (/^blob:/i.test(base) && typeof location !== 'undefined' && location.origin && location.origin !== 'null')
		base = location.origin + '/';
	let u;
	try {
		u = new URL(raw, base);
	} catch (_) {
		return raw;
	}
	if (ignoreSearch) u.search = '';
	u.hash = '';
	return u.href;
}

class Cache {
	constructor(name) {
		this._name = String(name);
		if (api.cacheOpen) api.cacheOpen(this._name);
	}
	_makeResponse(meta, body) {
		const h = new Headers();
		if (Array.isArray(meta.headers)) {
			for (const [k, v] of meta.headers) {
				try { h.append(k, v); } catch (_) {}
			}
		}
		const r = new Response(body instanceof ArrayBuffer ? body : new ArrayBuffer(0), {
			status: typeof meta.status === 'number' ? meta.status : 200,
			statusText: typeof meta.statusText === 'string' ? meta.statusText : 'OK',
			headers: h,
		});
		if (meta.url) r.url = meta.url;
		return r;
	}
	put(request, response) {
		const key = _cacheUrl(request, false);
		const hdrs = [];
		if (response && response.headers) {
			if (typeof response.headers.forEach === 'function')
				response.headers.forEach((v, k) => hdrs.push([String(k), String(v)]));
			else if (typeof response.headers.entries === 'function')
				for (const [k, v] of response.headers.entries())
					hdrs.push([String(k), String(v)]);
		}
		const srcRes = (response && typeof response.clone === 'function') ? response.clone() : response;
		const pBuf = (srcRes && typeof srcRes.arrayBuffer === 'function') ?
			srcRes.arrayBuffer() : Promise.resolve(new ArrayBuffer(0));
		return Promise.resolve(pBuf).then((buf) => {
			const bytes = buf instanceof ArrayBuffer ? buf :
				(ArrayBuffer.isView(buf) ?
					buf.buffer.slice(buf.byteOffset, buf.byteOffset + buf.byteLength) :
					new ArrayBuffer(0));
			const meta = JSON.stringify({
				url: key,
				status: (response && typeof response.status === 'number') ? response.status : 200,
				statusText: (response && typeof response.statusText === 'string') ? response.statusText : 'OK',
				headers: hdrs,
			});
			api.cachePut(this._name, key, meta, bytes);
		});
	}
	add(request) {
		return fetch(request).then((res) => {
			if (!res.ok) throw new TypeError('Cache.add failed: HTTP ' + res.status);
			return this.put(request, res);
		});
	}
	addAll(requests) {
		return Promise.all(Array.from(requests || [], (r) => this.add(r))).then(() => undefined);
	}
	_loadOne(key) {
		const hit = api.cacheGet(this._name, key);
		if (!hit) return undefined;
		try {
			return this._makeResponse(JSON.parse(hit.meta), hit.body);
		} catch (_) {
			return undefined;
		}
	}
	match(request, opts) {
		const ignoreSearch = !!(opts && opts.ignoreSearch);
		const key = _cacheUrl(request, ignoreSearch);
		if (!ignoreSearch)
			return Promise.resolve(this._loadOne(key));
		for (const raw of api.cacheScan(this._name)) {
			try {
				const m = JSON.parse(raw);
				if (m && m.url && _cacheUrl(m.url, true) === key)
					return Promise.resolve(this._loadOne(m.url));
			} catch (_) {}
		}
		return Promise.resolve(undefined);
	}
	matchAll(request, opts) {
		const out = [];
		const ignoreSearch = !!(opts && opts.ignoreSearch);
		const key = request === undefined ? null : _cacheUrl(request, ignoreSearch);
		for (const raw of api.cacheScan(this._name)) {
			try {
				const m = JSON.parse(raw);
				if (!m || !m.url) continue;
				if (key === null || (ignoreSearch ? _cacheUrl(m.url, true) : m.url) === key) {
					const r = this._loadOne(m.url);
					if (r) out.push(r);
				}
			} catch (_) {}
		}
		return Promise.resolve(out);
	}
	delete(request, opts) {
		const ignoreSearch = !!(opts && opts.ignoreSearch);
		const key = _cacheUrl(request, ignoreSearch);
		if (!ignoreSearch)
			return Promise.resolve(!!api.cacheDel(this._name, key));
		let deleted = false;
		for (const raw of api.cacheScan(this._name)) {
			try {
				const m = JSON.parse(raw);
				if (m && m.url && _cacheUrl(m.url, true) === key) {
					if (api.cacheDel(this._name, m.url)) deleted = true;
				}
			} catch (_) {}
		}
		return Promise.resolve(deleted);
	}
	keys(request, opts) {
		const out = [];
		const ignoreSearch = !!(opts && opts.ignoreSearch);
		const key = request === undefined ? null : _cacheUrl(request, ignoreSearch);
		for (const raw of api.cacheScan(this._name)) {
			try {
				const m = JSON.parse(raw);
				if (!m || !m.url) continue;
				if (key === null || (ignoreSearch ? _cacheUrl(m.url, true) : m.url) === key)
					out.push(new Request(m.url));
			} catch (_) {}
		}
		return Promise.resolve(out);
	}
}

class CacheStorage {
	open(name) {
		return Promise.resolve(new Cache(String(name)));
	}
	has(name) {
		const k = String(name);
		const list = api.cacheNames ? api.cacheNames() : [];
		return Promise.resolve(list.includes(k));
	}
	delete(name) {
		return Promise.resolve(api.cacheDrop ? !!api.cacheDrop(String(name)) : false);
	}
	keys() {
		return Promise.resolve(api.cacheNames ? api.cacheNames() : []);
	}
	match(request, opts) {
		if (opts && opts.cacheName)
			return new Cache(String(opts.cacheName)).match(request, opts);
		const names = api.cacheNames ? api.cacheNames() : [];
		const step = (i) => {
			if (i >= names.length) return Promise.resolve(undefined);
			return new Cache(names[i]).match(request, opts).then((r) => (r !== undefined ? r : step(i + 1)));
		};
		return step(0);
	}
}
const caches = new CacheStorage();

/* WebAssembly JS API backed by WAMR natives (main thread + workers) */
function _wasmBytes(src) {
	if (src instanceof ArrayBuffer)
		return src;
	if (ArrayBuffer.isView(src))
		return src.buffer.slice(src.byteOffset, src.byteOffset + src.byteLength);
	return null;
}

function _wasmRethrow(e) {
	if (e && typeof e.message === 'string') {
		if (e.message.startsWith('WASM_COMPILE:'))
			throw new WebAssembly.CompileError(e.message.slice(13));
		if (e.message.startsWith('WASM_LINK:'))
			throw new WebAssembly.LinkError(e.message.slice(10));
		if (e.message.startsWith('WASM_TRAP:'))
			throw new WebAssembly.RuntimeError(e.message.slice(10));
	}
	throw e;
}

class WebAssemblyCompileError extends Error {
	constructor(m = '') { super(m); this.name = 'CompileError'; }
}
class WebAssemblyLinkError extends Error {
	constructor(m = '') { super(m); this.name = 'LinkError'; }
}
class WebAssemblyRuntimeError extends Error {
	constructor(m = '') { super(m); this.name = 'RuntimeError'; }
}

class WebAssemblyMemory {
	constructor(desc = {}) {
		if (!desc || typeof desc !== 'object')
			throw new TypeError('WebAssembly.Memory descriptor must be an object');
		if (desc._sab != null) {
			this._id = -1;
			this._hid = -1;
			this._shared = true;
			this._sab = desc._sab;
			this._max = desc.maximum !== undefined ? (desc.maximum >>> 0) : 65536;
			this._buf = null;
			return;
		}
		if (desc._id != null) {
			this._id = desc._id;
			this._hid = -1;
			this._shared = !!desc.shared;
			this._sab = null;
			this._max = desc.maximum !== undefined ? (desc.maximum >>> 0) : 65536;
			this._buf = null;
			return;
		}
		const init = desc.initial >>> 0;
		const hasMax = desc.maximum !== undefined;
		const max = hasMax ? (desc.maximum >>> 0) : 65536;
		const shared = !!desc.shared;
		if (shared && !hasMax)
			throw new TypeError('Shared WebAssembly.Memory requires a maximum size');
		if (init > 65536 || max > 65536 || init > max)
			throw new RangeError('Invalid WebAssembly.Memory size');
		this._id = -1;
		this._hid = -1;
		this._shared = shared;
		this._sab = null;
		this._max = max;
		this._buf = null;
		if (api.wasmMemNew) {
			const res = api.wasmMemNew(init, max, shared);
			if (res && res.shared) {
				this._sab = res.sab;
			} else if (res && typeof res.hid === 'number') {
				this._hid = res.hid;
			}
		} else {
			this._buf = shared ? new SharedArrayBuffer(init * 65536) : new ArrayBuffer(init * 65536);
		}
	}
	get buffer() {
		if (this._sab) {
			if (api.wasmMemBytes) {
				const cur = api.wasmMemBytes(this._sab, 2);
				if (cur)
					this._sab = cur;
			}
			return this._sab;
		}
		if (this._id >= 0 && api.wasmMemBytes) {
			const b = api.wasmMemBytes(this._id, 0);
			if (b) {
				if (this._shared)
					this._sab = b;
				return b;
			}
			return new ArrayBuffer(0);
		}
		if (this._hid >= 0 && api.wasmMemBytes)
			return api.wasmMemBytes(this._hid, 1) || new ArrayBuffer(0);
		return this._buf || new ArrayBuffer(0);
	}
	grow(delta) {
		const d = delta >>> 0;
		if (this._sab && api.wasmMemGrow) {
			const old = api.wasmMemGrow(this._sab, d, 2);
			if (api.wasmMemBytes) {
				const cur = api.wasmMemBytes(this._sab, 2);
				if (cur)
					this._sab = cur;
			}
			return old;
		}
		if (this._id >= 0 && api.wasmMemGrow)
			return api.wasmMemGrow(this._id, d, 0);
		if (this._hid >= 0 && api.wasmMemGrow)
			return api.wasmMemGrow(this._hid, d, 1);
		if (this._id >= 0 || this._hid >= 0)
			throw new RangeError('Host WebAssembly.Memory.grow failed');
		const oldPages = (this._buf.byteLength / 65536) | 0;
		const nextPages = oldPages + d;
		if (nextPages > this._max || nextPages > 65536)
			throw new RangeError('WebAssembly.Memory.grow exceeds maximum');
		const nb = new ArrayBuffer(nextPages * 65536);
		new Uint8Array(nb).set(new Uint8Array(this._buf));
		this._buf = nb;
		return oldPages;
	}
}

class WebAssemblyGlobal {
	constructor(desc, val = 0) {
		if (!desc || typeof desc !== 'object')
			throw new TypeError('WebAssembly.Global descriptor must be an object');
		this._type = String(desc.value || 'i32');
		this._mutable = !!desc.mutable;
		if (desc._id != null) {
			this._id = desc._id;
			this._name = desc._name;
			return;
		}
		this._id = -1;
		this._val = this._coerce(val);
	}
	_coerce(v) {
		if (this._type === 'i32') return v | 0;
		if (this._type === 'f32') return Math.fround(Number(v));
		if (this._type === 'f64') return Number(v);
		return Number(v) || 0;
	}
	get value() {
		if (this._id >= 0 && api.wasmGlobalGet)
			return api.wasmGlobalGet(this._id, this._name);
		return this._val;
	}
	set value(v) {
		if (!this._mutable)
			throw new TypeError('Cannot set immutable WebAssembly.Global');
		if (this._id >= 0 && api.wasmGlobalSet) {
			api.wasmGlobalSet(this._id, this._name, v);
			return;
		}
		this._val = this._coerce(v);
	}
	valueOf() { return this.value; }
}

class WebAssemblyTable {
	constructor(desc = {}, val = null) {
		if (!desc || typeof desc !== 'object')
			throw new TypeError('WebAssembly.Table descriptor must be an object');
		const init = desc.initial >>> 0;
		this._max = desc.maximum !== undefined ? (desc.maximum >>> 0) : 0xffffffff;
		this._arr = new Array(init).fill(val);
	}
	get length() { return this._arr.length; }
	get(i) {
		i = i >>> 0;
		if (i >= this._arr.length)
			throw new RangeError('WebAssembly.Table index out of range');
		return this._arr[i];
	}
	set(i, v) {
		i = i >>> 0;
		if (i >= this._arr.length)
			throw new RangeError('WebAssembly.Table index out of range');
		this._arr[i] = v;
	}
	grow(delta, val = null) {
		const d = delta >>> 0;
		const prev = this._arr.length;
		if (prev + d > this._max)
			throw new RangeError('WebAssembly.Table.grow exceeds maximum');
		for (let i = 0; i < d; i++)
			this._arr.push(val);
		return prev;
	}
}

class WebAssemblyModule {
	constructor(bytes) {
		const ab = _wasmBytes(bytes);
		if (!ab || !api.wasmValidate || !api.wasmValidate(ab))
			throw new WebAssemblyCompileError('Invalid WebAssembly module');
		this._bytes = ab.slice(0);
	}
	static exports(mod) {
		if (!(mod instanceof WebAssemblyModule))
			throw new TypeError('Argument must be a WebAssembly.Module');
		const info = api.wasmInspect ? api.wasmInspect(mod._bytes) : null;
		return info && info.exports ? info.exports : [];
	}
	static imports(mod) {
		if (!(mod instanceof WebAssemblyModule))
			throw new TypeError('Argument must be a WebAssembly.Module');
		const info = api.wasmInspect ? api.wasmInspect(mod._bytes) : null;
		return info && info.imports ? info.imports : [];
	}
	static customSections(mod, name) {
		if (!(mod instanceof WebAssemblyModule))
			throw new TypeError('Argument must be a WebAssembly.Module');
		void name;
		return [];
	}
}

class WebAssemblyInstance {
	constructor(mod, imports) {
		if (!(mod instanceof WebAssemblyModule) || !api.wasmInstantiate)
			throw new TypeError('First argument must be a WebAssembly.Module');
		let info;
		try {
			info = api.wasmInstantiate(mod._bytes, imports);
		} catch (e) {
			_wasmRethrow(e);
		}
		this._id = info.id;
		const exports = Object.create(null);
		const raw = info.exports || {};
		for (const k of Object.keys(raw)) {
			const desc = raw[k];
			if (typeof desc === 'number' || desc === 'func') {
				const id = this._id;
				const key = typeof desc === 'number' ? desc : k;
				exports[k] = function (...args) {
					try {
						return api.wasmCall(id, key, ...args);
					} catch (e) {
						_wasmRethrow(e);
					}
				};
			} else if (desc === 'memory' || (desc && typeof desc === 'object' && desc.kind === 'memory')) {
				const sh = !!(desc && typeof desc === 'object' && desc.shared);
				const mx = (desc && typeof desc === 'object' && desc.maximum !== undefined) ? desc.maximum : 65536;
				exports[k] = new WebAssemblyMemory({ _id: this._id, shared: sh, maximum: mx });
			} else if (desc && typeof desc === 'object' && desc.kind === 'global') {
				exports[k] = new WebAssemblyGlobal({
					value: desc.value,
					mutable: desc.mutable,
					_id: this._id,
					_name: k,
				});
			} else if (desc === 'table') {
				exports[k] = new WebAssemblyTable({ initial: 0 });
			}
		}
		this.exports = Object.freeze(exports);
	}
}

function _wasmRespBytes(source) {
	return Promise.resolve(source).then((r) => {
		if (r && typeof r.arrayBuffer === 'function') {
			if ('ok' in r && !r.ok)
				throw new TypeError('WebAssembly streaming HTTP error: ' + r.status);
			return r.arrayBuffer();
		}
		return r;
	});
}

const WebAssembly = {
	CompileError: WebAssemblyCompileError,
	LinkError: WebAssemblyLinkError,
	RuntimeError: WebAssemblyRuntimeError,
	Module: WebAssemblyModule,
	Instance: WebAssemblyInstance,
	Memory: WebAssemblyMemory,
	Global: WebAssemblyGlobal,
	Table: WebAssemblyTable,
	validate(bytes) {
		const ab = _wasmBytes(bytes);
		return !!(ab && api.wasmValidate && api.wasmValidate(ab));
	},
	compile(bytes) {
		try {
			return Promise.resolve(new WebAssemblyModule(bytes));
		} catch (e) {
			return Promise.reject(e);
		}
	},
	compileStreaming(source) {
		return _wasmRespBytes(source).then((buf) => WebAssembly.compile(buf));
	},
	instantiate(src, imports) {
		try {
			if (src instanceof WebAssemblyModule)
				return Promise.resolve(new WebAssemblyInstance(src, imports));
			const mod = new WebAssemblyModule(src);
			const inst = new WebAssemblyInstance(mod, imports);
			return Promise.resolve({ module: mod, instance: inst });
		} catch (e) {
			return Promise.reject(e);
		}
	},
	instantiateStreaming(source, imports) {
		return _wasmRespBytes(source).then((buf) => WebAssembly.instantiate(buf, imports));
	},
	[Symbol.toStringTag]: 'WebAssembly',
};

/* Web Audio API (AudioContext, webkitAudioContext, OfflineAudioContext)
 * Real-time DSP graph backed by native PulseAudio/ALSA PCM ring sink
 * (ext/script/webaudio.c) with graceful silent fallback when SOIE_AUDIO=none. */
const WA_QUANTUM = 128;
const WA_SILENCE = new Float32Array(WA_QUANTUM);

class AudioParam {
	constructor(ctx, def = 0, min = -3.4028235e38, max = 3.4028235e38, rate = 'a-rate') {
		this._ctx = ctx;
		this._val = def;
		this.defaultValue = def;
		this.minValue = min;
		this.maxValue = max;
		this.automationRate = rate;
		this._events = [];
		this._inputs = new Set();
	}
	get value() {
		return this._valueAt(this._ctx ? this._ctx.currentTime : 0);
	}
	set value(v) {
		v = Number(v);
		if (!Number.isFinite(v))
			return;
		this._val = Math.min(this.maxValue, Math.max(this.minValue, v));
	}
	_addEv(ev) {
		this._events.push(ev);
		this._events.sort((a, b) => a.t - b.t);
		return this;
	}
	setValueAtTime(value, startTime) {
		return this._addEv({ k: 'set', v: Number(value), t: Math.max(0, Number(startTime)) });
	}
	linearRampToValueAtTime(value, endTime) {
		return this._addEv({ k: 'lin', v: Number(value), t: Math.max(0, Number(endTime)) });
	}
	exponentialRampToValueAtTime(value, endTime) {
		return this._addEv({ k: 'exp', v: Number(value), t: Math.max(0, Number(endTime)) });
	}
	setTargetAtTime(target, startTime, timeConstant) {
		return this._addEv({ k: 'tgt', v: Number(target), t: Math.max(0, Number(startTime)),
			tc: Math.max(0, Number(timeConstant)) });
	}
	setValueCurveAtTime(values, startTime, duration) {
		const arr = Float32Array.from(values);
		return this._addEv({ k: 'curve', arr, t: Math.max(0, Number(startTime)),
			d: Math.max(1e-9, Number(duration)) });
	}
	cancelScheduledValues(cancelTime) {
		const ct = Number(cancelTime);
		this._events = this._events.filter((e) => e.t < ct);
		return this;
	}
	cancelAndHoldAtTime(cancelTime) {
		const ct = Math.max(0, Number(cancelTime));
		const cur = this._valueAt(ct);
		this._events = this._events.filter((e) => e.t < ct);
		this._events.push({ k: 'set', v: cur, t: ct });
		return this;
	}
	_valueAt(t) {
		const evs = this._events;
		let v = this._val;
		if (!evs.length)
			return v;
		let prevT = 0, prevV = this._val;
		for (let i = 0; i < evs.length; i++) {
			const e = evs[i];
			if (e.k === 'lin' || e.k === 'exp') {
				if (t < e.t) {
					const span = e.t - prevT;
					const f = span > 0 ? Math.max(0, Math.min(1, (t - prevT) / span)) : 1;
					if (e.k === 'lin')
						v = prevV + (e.v - prevV) * f;
					else if (prevV !== 0 && e.v !== 0 && (prevV > 0) === (e.v > 0))
						v = prevV * Math.pow(e.v / prevV, f);
					else
						v = prevV + (e.v - prevV) * f;
					return Math.min(this.maxValue, Math.max(this.minValue, v));
				}
				prevV = v = e.v;
				prevT = e.t;
			} else if (e.t > t) {
				break;
			} else if (e.k === 'set') {
				prevV = v = e.v;
				prevT = e.t;
			} else if (e.k === 'tgt') {
				const nextT = i + 1 < evs.length ? Math.min(t, evs[i + 1].t) : t;
				const dt = Math.max(0, nextT - e.t);
				v = e.tc > 0 ? e.v + (prevV - e.v) * Math.exp(-dt / e.tc) : e.v;
				prevV = v;
				prevT = nextT;
			} else if (e.k === 'curve') {
				const arr = e.arr;
				if (arr.length === 0) {
					prevT = e.t + e.d;
				} else if (t >= e.t + e.d) {
					prevV = v = arr[arr.length - 1];
					prevT = e.t + e.d;
				} else {
					const pos = ((t - e.t) / e.d) * (arr.length - 1);
					const idx = Math.floor(pos);
					const frac = pos - idx;
					v = idx + 1 < arr.length
						? arr[idx] + (arr[idx + 1] - arr[idx]) * frac
						: arr[arr.length - 1];
					return Math.min(this.maxValue, Math.max(this.minValue, v));
				}
			}
		}
		return Math.min(this.maxValue, Math.max(this.minValue, v));
	}
	_modAt(t0, frames, sr, stamp) {
		if (!this._inputs.size)
			return null;
		let sum = null;
		for (const src of this._inputs) {
			const pair = src._render(t0, frames, sr, stamp);
			if (!pair)
				continue;
			if (!sum)
				sum = new Float32Array(frames);
			const l = pair[0];
			for (let i = 0; i < frames; i++)
				sum[i] += l[i];
		}
		return sum;
	}
}

class AudioParamMap extends Map {}

class AudioBuffer {
	constructor(opts) {
		if (!opts || typeof opts !== 'object')
			throw new TypeError('AudioBuffer options required');
		const nch = (opts.numberOfChannels ?? 1) | 0;
		const len = (opts.length ?? 0) | 0;
		const sr = Number(opts.sampleRate);
		if (nch < 1 || nch > 32)
			throw new DOMException('Invalid numberOfChannels', 'NotSupportedError');
		if (len < 1)
			throw new DOMException('Invalid AudioBuffer length', 'NotSupportedError');
		if (!Number.isFinite(sr) || sr < 3000 || sr > 768000)
			throw new DOMException('Invalid sampleRate', 'NotSupportedError');
		this.numberOfChannels = nch;
		this.length = len;
		this.sampleRate = sr;
		this.duration = len / sr;
		this._ch = [];
		for (let i = 0; i < nch; i++)
			this._ch.push(new Float32Array(len));
	}
	getChannelData(ch) {
		ch = ch | 0;
		if (ch < 0 || ch >= this._ch.length)
			throw new DOMException('Channel index out of bounds', 'IndexSizeError');
		return this._ch[ch];
	}
	copyFromChannel(dest, ch, offset = 0) {
		const src = this.getChannelData(ch);
		const off = Math.max(0, offset | 0);
		const n = Math.min(dest.length, Math.max(0, src.length - off));
		for (let i = 0; i < n; i++)
			dest[i] = src[off + i];
	}
	copyToChannel(src, ch, offset = 0) {
		const dst = this.getChannelData(ch);
		const off = Math.max(0, offset | 0);
		const n = Math.min(src.length, Math.max(0, dst.length - off));
		for (let i = 0; i < n; i++)
			dst[off + i] = src[i];
	}
}

class AudioNode extends EventTarget {
	constructor(ctx, nIn = 1, nOut = 1) {
		super();
		this.context = ctx;
		this.numberOfInputs = nIn;
		this.numberOfOutputs = nOut;
		this.channelCount = 2;
		this.channelCountMode = 'max';
		this.channelInterpretation = 'speakers';
		this._inputs = new Set();
		this._outputs = new Set();
		this._paramOutputs = new Set();
		this._lastStamp = -1;
		this._lastPair = null;
		this._visiting = false;
	}
	connect(dest, outputIndex = 0, inputIndex = 0) {
		if (dest instanceof AudioParam) {
			this._paramOutputs.add(dest);
			dest._inputs.add(this);
			return undefined;
		}
		if (!(dest instanceof AudioNode))
			throw new TypeError('connect target must be AudioNode or AudioParam');
		if (dest.context !== this.context)
			throw new DOMException('Cannot connect across AudioContexts', 'InvalidAccessError');
		this._outputs.add(dest);
		dest._inputs.add(this);
		if (this._onConnect)
			this._onConnect(dest, outputIndex, inputIndex);
		return dest;
	}
	disconnect(dest) {
		if (dest === undefined || typeof dest === 'number') {
			for (const d of this._outputs)
				d._inputs.delete(this);
			this._outputs.clear();
			for (const p of this._paramOutputs)
				p._inputs.delete(this);
			this._paramOutputs.clear();
		} else if (dest instanceof AudioParam) {
			this._paramOutputs.delete(dest);
			dest._inputs.delete(this);
		} else if (dest instanceof AudioNode) {
			this._outputs.delete(dest);
			dest._inputs.delete(this);
		}
		if (this._onDisconnect)
			this._onDisconnect();
	}
	_mixInputs(t0, frames, sr, stamp) {
		let l = null, r = null;
		for (const src of this._inputs) {
			const pair = src._render(t0, frames, sr, stamp);
			if (!pair)
				continue;
			if (!l) {
				if (!this._mixL || this._mixL.length !== frames) {
					this._mixL = new Float32Array(frames);
					this._mixR = new Float32Array(frames);
					this._mixPair = [this._mixL, this._mixR];
				}
				l = this._mixL;
				r = this._mixR;
				l.set(pair[0]);
				r.set(pair[1]);
			} else {
				const sl = pair[0], sr2 = pair[1];
				for (let i = 0; i < frames; i++) {
					l[i] += sl[i];
					r[i] += sr2[i];
				}
			}
		}
		return l ? this._mixPair : null;
	}
	_render(t0, frames, sr, stamp) {
		if (this._lastStamp === stamp)
			return this._lastPair;
		if (this._visiting)
			return null;
		this._visiting = true;
		try {
			this._lastPair = this._process(t0, frames, sr, stamp);
		} finally {
			this._visiting = false;
			this._lastStamp = stamp;
		}
		return this._lastPair;
	}
	_process(t0, frames, sr, stamp) {
		return this._mixInputs(t0, frames, sr, stamp);
	}
}

class AudioDestinationNode extends AudioNode {
	constructor(ctx, maxCh = 2) {
		super(ctx, 1, 0);
		this.maxChannelCount = maxCh;
	}
	_process(t0, frames, sr, stamp) {
		if (this._inputs.size === 1) {
			for (const src of this._inputs)
				return src._render(t0, frames, sr, stamp);
		}
		return this._mixInputs(t0, frames, sr, stamp);
	}
}

class AudioScheduledSourceNode extends AudioNode {
	constructor(ctx) {
		super(ctx, 0, 1);
		this._started = false;
		this._startTime = 0;
		this._stopTime = Infinity;
		this._ended = false;
	}
	start(when = 0) {
		if (this._started)
			throw new DOMException('Cannot call start more than once', 'InvalidStateError');
		this._started = true;
		const now = this.context.currentTime;
		this._startTime = Math.max(now, Number(when) || 0);
		this.context._addActive(this);
	}
	stop(when = 0) {
		if (!this._started)
			throw new DOMException('Cannot call stop before start', 'InvalidStateError');
		const now = this.context.currentTime;
		this._stopTime = Math.max(now, Number(when) || 0);
	}
	_finish() {
		if (this._ended)
			return;
		this._ended = true;
		this.context._removeActive(this);
		if (this.context._offline) {
			dispatch(this, new Event('ended'));
		} else {
			addTimer(() => dispatch(this, new Event('ended')), 0, [], false);
		}
	}
}
handlerProps(AudioScheduledSourceNode.prototype, ['ended']);

class AudioBufferSourceNode extends AudioScheduledSourceNode {
	constructor(ctx, opts = {}) {
		super(ctx);
		this.buffer = opts.buffer || null;
		this.playbackRate = new AudioParam(ctx, opts.playbackRate ?? 1, -3.4e38, 3.4e38);
		this.detune = new AudioParam(ctx, opts.detune ?? 0, -3.4e38, 3.4e38);
		this.loop = !!opts.loop;
		this.loopStart = Number(opts.loopStart) || 0;
		this.loopEnd = Number(opts.loopEnd) || 0;
		this._pos = 0;
		this._offset = 0;
		this._dur = Infinity;
		this._played = 0;
	}
	start(when = 0, offset = 0, duration) {
		super.start(when);
		this._offset = Math.max(0, Number(offset) || 0);
		this._dur = duration !== undefined ? Math.max(0, Number(duration)) : Infinity;
		this._pos = this.buffer ? this._offset * this.buffer.sampleRate : 0;
		this._played = 0;
	}
	_process(t0, frames, sr, stamp) {
		if (!this._started || this._ended || !this.buffer)
			return null;
		const dt = frames / sr;
		if (t0 + dt <= this._startTime)
			return null;
		if (t0 >= this._stopTime) {
			this._finish();
			return null;
		}
		const buf = this.buffer;
		const len = buf.length;
		if (len === 0) {
			this._finish();
			return null;
		}
		const ch0 = buf._ch[0];
		const ch1 = buf.numberOfChannels > 1 ? buf._ch[1] : ch0;
		const mono = (ch1 === ch0);
		if (!this._outL || this._outL.length !== frames) {
			this._outL = new Float32Array(frames);
			this._outR = new Float32Array(frames);
			this._outPair = [this._outL, this._outR];
		}
		const l = this._outL;
		const r = this._outR;
		const rateBase = this.playbackRate._valueAt(t0);
		const det = this.detune._valueAt(t0);
		const step = (buf.sampleRate / sr) * rateBase * (det === 0 ? 1 : Math.pow(2, det / 1200));
		const iStart = t0 < this._startTime ? Math.min(frames, Math.ceil((this._startTime - t0) * sr)) : 0;
		let iEnd = frames;
		let finished = false;
		if (this._stopTime < t0 + dt) {
			iEnd = Math.min(iEnd, Math.max(iStart, Math.ceil((this._stopTime - t0) * sr)));
			finished = true;
		}
		if (this._dur !== Infinity) {
			const rem = Math.ceil((this._dur - this._played) * sr);
			if (iStart + rem < iEnd) {
				iEnd = Math.max(iStart, iStart + rem);
				finished = true;
			}
		}
		if (!this.loop && step > 0) {
			let p = this._pos;
			if (p < 0 || p >= len) {
				this._finish();
				return null;
			}
			let n = iEnd - iStart;
			const maxN = Math.ceil((len - p) / step);
			if (maxN <= n) {
				n = Math.max(0, maxN);
				finished = true;
			}
			if (iStart > 0) {
				l.fill(0, 0, iStart);
				if (!mono) r.fill(0, 0, iStart);
			}
			const stopI = iStart + n;
			if (step === 1 && p === (p | 0)) {
				const p0 = p | 0;
				const avail = Math.min(n, len - p0);
				if (avail > 0) {
					l.set(ch0.subarray(p0, p0 + avail), iStart);
					if (!mono) r.set(ch1.subarray(p0, p0 + avail), iStart);
				}
				p += avail;
				if (avail < n) {
					l.fill(0, iStart + avail, stopI);
					if (!mono) r.fill(0, iStart + avail, stopI);
				}
			} else if (mono) {
				const last = len - 1;
				for (let i = iStart; i < stopI; i++) {
					const i0 = p | 0;
					const frac = p - i0;
					const s0 = ch0[i0];
					const i1 = i0 < last ? i0 + 1 : last;
					l[i] = s0 + (ch0[i1] - s0) * frac;
					p += step;
				}
			} else {
				const last = len - 1;
				for (let i = iStart; i < stopI; i++) {
					const i0 = p | 0;
					const frac = p - i0;
					const i1 = i0 < last ? i0 + 1 : last;
					const s0 = ch0[i0];
					const s1 = ch1[i0];
					l[i] = s0 + (ch0[i1] - s0) * frac;
					r[i] = s1 + (ch1[i1] - s1) * frac;
					p += step;
				}
			}
			if (stopI < frames) {
				l.fill(0, stopI, frames);
				if (!mono) r.fill(0, stopI, frames);
			}
			if (mono)
				r.set(l);
			this._pos = p;
			this._played += n / sr;
			if (finished)
				this._finish();
			return this._outPair;
		}
		l.fill(0);
		r.fill(0);
		let loopS = this.loopStart > 0 ? this.loopStart * buf.sampleRate : 0;
		let loopE = this.loopEnd > loopS && this.loopEnd <= buf.duration
			? this.loopEnd * buf.sampleRate : len;
		if (loopE <= loopS) {
			loopS = 0;
			loopE = len;
		}
		const loopSpan = loopE - loopS;
		let p = this._pos;
		let played = this._played;
		const invSr = 1 / sr;
		for (let i = iStart; i < iEnd; i++) {
			if (this.loop) {
				if (p >= loopE)
					p = loopS + ((p - loopS) % loopSpan);
				else if (p < 0)
					p = loopE - 1;
			} else if (p < 0 || p >= len) {
				finished = true;
				break;
			}
			const i0 = Math.floor(p);
			const frac = p - i0;
			const i1 = i0 + 1 < len ? i0 + 1 : (this.loop ? Math.floor(loopS) : i0);
			l[i] = ch0[i0] + (ch0[i1] - ch0[i0]) * frac;
			r[i] = ch1[i0] + (ch1[i1] - ch1[i0]) * frac;
			p += step;
			played += invSr;
		}
		this._pos = p;
		this._played = played;
		if (finished)
			this._finish();
		return this._outPair;
	}
}

class PeriodicWave {
	constructor(ctx, opts = {}) {
		this._real = opts.real ? Float32Array.from(opts.real) : new Float32Array([0, 0]);
		this._imag = opts.imag ? Float32Array.from(opts.imag) : new Float32Array([0, 1]);
		this._norm = !opts.disableNormalization;
	}
}

class OscillatorNode extends AudioScheduledSourceNode {
	constructor(ctx, opts = {}) {
		super(ctx);
		this.type = opts.type || 'sine';
		this.frequency = new AudioParam(ctx, opts.frequency ?? 440, -srLimit(ctx), srLimit(ctx));
		this.detune = new AudioParam(ctx, opts.detune ?? 0, -153600, 153600);
		this._phase = 0;
		this._wave = opts.periodicWave || null;
		if (this._wave)
			this.type = 'custom';
	}
	setPeriodicWave(wave) {
		this._wave = wave;
		this.type = 'custom';
	}
	_process(t0, frames, sr, stamp) {
		if (!this._started || this._ended)
			return null;
		const dt = frames / sr;
		if (t0 + dt <= this._startTime)
			return null;
		if (t0 >= this._stopTime) {
			this._finish();
			return null;
		}
		const l = new Float32Array(frames);
		const r = new Float32Array(frames);
		const fMod = this.frequency._modAt(t0, frames, sr, stamp);
		const dMod = this.detune._modAt(t0, frames, sr, stamp);
		const type = this.type;
		const TWO_PI = Math.PI * 2;
		let finished = false;
		for (let i = 0; i < frames; i++) {
			const t = t0 + i / sr;
			if (t < this._startTime)
				continue;
			if (t >= this._stopTime) {
				finished = true;
				break;
			}
			const f = this.frequency._valueAt(t) + (fMod ? fMod[i] : 0);
			const d = this.detune._valueAt(t) + (dMod ? dMod[i] : 0);
			const hz = d !== 0 ? f * Math.pow(2, d / 1200) : f;
			const ph = this._phase;
			let s = 0;
			if (type === 'sine') {
				s = Math.sin(TWO_PI * ph);
			} else if (type === 'square') {
				s = ph < 0.5 ? 1 : -1;
			} else if (type === 'sawtooth') {
				s = 2 * ph - 1;
			} else if (type === 'triangle') {
				s = ph < 0.25 ? 4 * ph : ph < 0.75 ? 2 - 4 * ph : 4 * ph - 4;
			} else if (type === 'custom' && this._wave) {
				const re = this._wave._real, im = this._wave._imag;
				const n = Math.min(re.length, im.length, 32);
				for (let k = 1; k < n; k++) {
					const a = TWO_PI * k * ph;
					s += re[k] * Math.cos(a) + im[k] * Math.sin(a);
				}
			} else {
				s = Math.sin(TWO_PI * ph);
			}
			l[i] = r[i] = s;
			this._phase = ph + hz / sr;
			if (this._phase >= 1)
				this._phase -= Math.floor(this._phase);
			else if (this._phase < 0)
				this._phase -= Math.floor(this._phase);
		}
		if (finished)
			this._finish();
		return [l, r];
	}
}

function srLimit(ctx) {
	return ctx ? ctx.sampleRate / 2 : 22050;
}

class ConstantSourceNode extends AudioScheduledSourceNode {
	constructor(ctx, opts = {}) {
		super(ctx);
		this.offset = new AudioParam(ctx, opts.offset ?? 1);
	}
	_process(t0, frames, sr, stamp) {
		if (!this._started || this._ended)
			return null;
		if (t0 + frames / sr <= this._startTime)
			return null;
		if (t0 >= this._stopTime) {
			this._finish();
			return null;
		}
		const l = new Float32Array(frames);
		const r = new Float32Array(frames);
		const mod = this.offset._modAt(t0, frames, sr, stamp);
		let finished = false;
		for (let i = 0; i < frames; i++) {
			const t = t0 + i / sr;
			if (t < this._startTime)
				continue;
			if (t >= this._stopTime) {
				finished = true;
				break;
			}
			const v = this.offset._valueAt(t) + (mod ? mod[i] : 0);
			l[i] = r[i] = v;
		}
		if (finished)
			this._finish();
		return [l, r];
	}
}

class GainNode extends AudioNode {
	constructor(ctx, opts = {}) {
		super(ctx, 1, 1);
		this.gain = new AudioParam(ctx, opts.gain ?? 1);
	}
	_process(t0, frames, sr, stamp) {
		const inp = this._mixInputs(t0, frames, sr, stamp);
		if (!inp)
			return null;
		const l = inp[0], r = inp[1];
		const mod = this.gain._modAt(t0, frames, sr, stamp);
		if (!mod && !this.gain._events.length) {
			const g0 = this.gain._val;
			if (g0 === 1)
				return inp;
			for (let i = 0; i < frames; i++) {
				l[i] *= g0;
				r[i] *= g0;
			}
			return inp;
		}
		for (let i = 0; i < frames; i++) {
			const gv = this.gain._valueAt(t0 + i / sr) + (mod ? mod[i] : 0);
			l[i] *= gv;
			r[i] *= gv;
		}
		return inp;
	}
}

class StereoPannerNode extends AudioNode {
	constructor(ctx, opts = {}) {
		super(ctx, 1, 1);
		this.pan = new AudioParam(ctx, opts.pan ?? 0, -1, 1);
	}
	_process(t0, frames, sr, stamp) {
		const inp = this._mixInputs(t0, frames, sr, stamp);
		if (!inp)
			return null;
		const l = inp[0], r = inp[1];
		const p = Math.max(-1, Math.min(1, this.pan._valueAt(t0)));
		const x = (p + 1) * 0.5;
		const gL = Math.cos(x * Math.PI * 0.5);
		const gR = Math.sin(x * Math.PI * 0.5);
		for (let i = 0; i < frames; i++) {
			const lv = l[i], rv = r[i];
			if (p <= 0) {
				l[i] = lv + rv * gL;
				r[i] = rv * gR;
			} else {
				l[i] = lv * gL;
				r[i] = rv + lv * gR;
			}
		}
		return inp;
	}
}

class BiquadFilterNode extends AudioNode {
	constructor(ctx, opts = {}) {
		super(ctx, 1, 1);
		this.type = opts.type || 'lowpass';
		this.frequency = new AudioParam(ctx, opts.frequency ?? 350, 0, srLimit(ctx));
		this.detune = new AudioParam(ctx, opts.detune ?? 0);
		this.Q = new AudioParam(ctx, opts.Q ?? 1);
		this.gain = new AudioParam(ctx, opts.gain ?? 0);
		this._x1L = 0; this._x2L = 0; this._y1L = 0; this._y2L = 0;
		this._x1R = 0; this._x2R = 0; this._y1R = 0; this._y2R = 0;
	}
	_coeffs(t, sr) {
		const det = this.detune._valueAt(t);
		const f0 = Math.max(1e-3, Math.min(sr * 0.499,
			this.frequency._valueAt(t) * Math.pow(2, det / 1200)));
		const Q = Math.max(1e-4, this.Q._valueAt(t));
		const dB = this.gain._valueAt(t);
		const w0 = 2 * Math.PI * f0 / sr;
		const cw = Math.cos(w0), sw = Math.sin(w0);
		const A = Math.pow(10, dB / 40);
		let b0 = 1, b1 = 0, b2 = 0, a0 = 1, a1 = 0, a2 = 0;
		const alpha = sw / (2 * Q);
		switch (this.type) {
		case 'lowpass':
			b0 = (1 - cw) / 2; b1 = 1 - cw; b2 = (1 - cw) / 2;
			a0 = 1 + alpha; a1 = -2 * cw; a2 = 1 - alpha;
			break;
		case 'highpass':
			b0 = (1 + cw) / 2; b1 = -(1 + cw); b2 = (1 + cw) / 2;
			a0 = 1 + alpha; a1 = -2 * cw; a2 = 1 - alpha;
			break;
		case 'bandpass':
			b0 = alpha; b1 = 0; b2 = -alpha;
			a0 = 1 + alpha; a1 = -2 * cw; a2 = 1 - alpha;
			break;
		case 'notch':
			b0 = 1; b1 = -2 * cw; b2 = 1;
			a0 = 1 + alpha; a1 = -2 * cw; a2 = 1 - alpha;
			break;
		case 'allpass':
			b0 = 1 - alpha; b1 = -2 * cw; b2 = 1 + alpha;
			a0 = 1 + alpha; a1 = -2 * cw; a2 = 1 - alpha;
			break;
		case 'peaking':
			b0 = 1 + alpha * A; b1 = -2 * cw; b2 = 1 - alpha * A;
			a0 = 1 + alpha / A; a1 = -2 * cw; a2 = 1 - alpha / A;
			break;
		case 'lowshelf': {
			const sq = 2 * Math.sqrt(A) * sw / Math.SQRT2;
			b0 = A * ((A + 1) - (A - 1) * cw + sq);
			b1 = 2 * A * ((A - 1) - (A + 1) * cw);
			b2 = A * ((A + 1) - (A - 1) * cw - sq);
			a0 = (A + 1) + (A - 1) * cw + sq;
			a1 = -2 * ((A - 1) + (A + 1) * cw);
			a2 = (A + 1) + (A - 1) * cw - sq;
			break;
		}
		case 'highshelf': {
			const sq = 2 * Math.sqrt(A) * sw / Math.SQRT2;
			b0 = A * ((A + 1) + (A - 1) * cw + sq);
			b1 = -2 * A * ((A - 1) + (A + 1) * cw);
			b2 = A * ((A + 1) + (A - 1) * cw - sq);
			a0 = (A + 1) - (A - 1) * cw + sq;
			a1 = 2 * ((A - 1) - (A + 1) * cw);
			a2 = (A + 1) - (A - 1) * cw - sq;
			break;
		}
		}
		return [b0 / a0, b1 / a0, b2 / a0, a1 / a0, a2 / a0];
	}
	getFrequencyResponse(freqHz, magOut, phaseOut) {
		const sr = this.context.sampleRate;
		const [b0, b1, b2, a1, a2] = this._coeffs(this.context.currentTime, sr);
		for (let i = 0; i < freqHz.length; i++) {
			const w = 2 * Math.PI * freqHz[i] / sr;
			const c1 = Math.cos(w), s1 = Math.sin(w);
			const c2 = Math.cos(2 * w), s2 = Math.sin(2 * w);
			const nr = b0 + b1 * c1 + b2 * c2;
			const ni = -b1 * s1 - b2 * s2;
			const dr = 1 + a1 * c1 + a2 * c2;
			const di = -a1 * s1 - a2 * s2;
			const d2 = dr * dr + di * di || 1e-30;
			const hr = (nr * dr + ni * di) / d2;
			const hi = (ni * dr - nr * di) / d2;
			magOut[i] = Math.hypot(hr, hi);
			phaseOut[i] = Math.atan2(hi, hr);
		}
	}
	_process(t0, frames, sr, stamp) {
		const inp = this._mixInputs(t0, frames, sr, stamp);
		if (!inp)
			return null;
		const [b0, b1, b2, a1, a2] = this._coeffs(t0, sr);
		const l = inp[0], r = inp[1];
		let x1L = this._x1L, x2L = this._x2L, y1L = this._y1L, y2L = this._y2L;
		let x1R = this._x1R, x2R = this._x2R, y1R = this._y1R, y2R = this._y2R;
		for (let i = 0; i < frames; i++) {
			const xl = l[i];
			const yl = b0 * xl + b1 * x1L + b2 * x2L - a1 * y1L - a2 * y2L;
			x2L = x1L; x1L = xl; y2L = y1L; y1L = yl;
			l[i] = yl;
			const xr = r[i];
			const yr = b0 * xr + b1 * x1R + b2 * x2R - a1 * y1R - a2 * y2R;
			x2R = x1R; x1R = xr; y2R = y1R; y1R = yr;
			r[i] = yr;
		}
		this._x1L = x1L; this._x2L = x2L; this._y1L = y1L; this._y2L = y2L;
		this._x1R = x1R; this._x2R = x2R; this._y1R = y1R; this._y2R = y2R;
		return inp;
	}
}

class DelayNode extends AudioNode {
	constructor(ctx, maxDelayTime = 1) {
		super(ctx, 1, 1);
		const maxD = typeof maxDelayTime === 'object'
			? (maxDelayTime.maxDelayTime ?? 1) : Number(maxDelayTime);
		this._maxD = Math.max(0.001, Math.min(180, maxD || 1));
		this.delayTime = new AudioParam(ctx,
			typeof maxDelayTime === 'object' ? (maxDelayTime.delayTime ?? 0) : 0,
			0, this._maxD);
		this._cap = Math.ceil(this._maxD * ctx.sampleRate) + WA_QUANTUM;
		this._bufL = new Float32Array(this._cap);
		this._bufR = new Float32Array(this._cap);
		this._wp = 0;
	}
	_process(t0, frames, sr, stamp) {
		const inp = this._mixInputs(t0, frames, sr, stamp);
		const l = new Float32Array(frames);
		const r = new Float32Array(frames);
		const inL = inp ? inp[0] : null;
		const inR = inp ? inp[1] : null;
		const dS = Math.max(0, Math.min(this._cap - 1, Math.round(this.delayTime._valueAt(t0) * sr)));
		const cap = this._cap;
		for (let i = 0; i < frames; i++) {
			this._bufL[this._wp] = inL ? inL[i] : 0;
			this._bufR[this._wp] = inR ? inR[i] : 0;
			const rp = (this._wp - dS + cap) % cap;
			l[i] = this._bufL[rp];
			r[i] = this._bufR[rp];
			this._wp = (this._wp + 1) % cap;
		}
		return [l, r];
	}
}

class WaveShaperNode extends AudioNode {
	constructor(ctx, opts = {}) {
		super(ctx, 1, 1);
		this.curve = opts.curve || null;
		this.oversample = opts.oversample || 'none';
	}
	_process(t0, frames, sr, stamp) {
		const inp = this._mixInputs(t0, frames, sr, stamp);
		if (!inp || !this.curve || this.curve.length < 2)
			return inp;
		const c = this.curve, n = c.length - 1;
		const l = inp[0], r = inp[1];
		for (let i = 0; i < frames; i++) {
			const xl = Math.max(-1, Math.min(1, l[i]));
			const pl = (xl + 1) * 0.5 * n;
			const il = Math.min(n - 1, Math.floor(pl));
			l[i] = c[il] + (c[il + 1] - c[il]) * (pl - il);
			const xr = Math.max(-1, Math.min(1, r[i]));
			const pr = (xr + 1) * 0.5 * n;
			const ir = Math.min(n - 1, Math.floor(pr));
			r[i] = c[ir] + (c[ir + 1] - c[ir]) * (pr - ir);
		}
		return inp;
	}
}

class DynamicsCompressorNode extends AudioNode {
	constructor(ctx, opts = {}) {
		super(ctx, 1, 1);
		this.threshold = new AudioParam(ctx, opts.threshold ?? -24, -100, 0);
		this.knee = new AudioParam(ctx, opts.knee ?? 30, 0, 40);
		this.ratio = new AudioParam(ctx, opts.ratio ?? 12, 1, 20);
		this.attack = new AudioParam(ctx, opts.attack ?? 0.003, 0, 1);
		this.release = new AudioParam(ctx, opts.release ?? 0.25, 0, 1);
		this.reduction = 0;
	}
}

class AnalyserNode extends AudioNode {
	constructor(ctx, opts = {}) {
		super(ctx, 1, 1);
		this._fftSize = opts.fftSize || 2048;
		this.minDecibels = opts.minDecibels ?? -100;
		this.maxDecibels = opts.maxDecibels ?? -30;
		this.smoothingTimeConstant = opts.smoothingTimeConstant ?? 0.8;
		this._ring = new Float32Array(32768);
		this._wp = 0;
		this._prevMag = null;
	}
	get fftSize() { return this._fftSize; }
	set fftSize(v) {
		v = v | 0;
		if (v >= 32 && v <= 32768 && (v & (v - 1)) === 0)
			this._fftSize = v;
	}
	get frequencyBinCount() { return this._fftSize >> 1; }
	_process(t0, frames, sr, stamp) {
		const inp = this._mixInputs(t0, frames, sr, stamp);
		if (inp) {
			const l = inp[0], r = inp[1];
			for (let i = 0; i < frames; i++) {
				this._ring[this._wp] = 0.5 * (l[i] + r[i]);
				this._wp = (this._wp + 1) & 32767;
			}
		}
		return inp;
	}
	getFloatTimeDomainData(arr) {
		const n = Math.min(arr.length, this._fftSize);
		const start = (this._wp - n + 32768) & 32767;
		for (let i = 0; i < n; i++)
			arr[i] = this._ring[(start + i) & 32767];
	}
	getByteTimeDomainData(arr) {
		const n = Math.min(arr.length, this._fftSize);
		const start = (this._wp - n + 32768) & 32767;
		for (let i = 0; i < n; i++) {
			const s = this._ring[(start + i) & 32767];
			arr[i] = Math.max(0, Math.min(255, Math.floor(128 * (s + 1))));
		}
	}
	_computeFreqDb(bins) {
		const N = this._fftSize;
		const time = new Float32Array(N);
		this.getFloatTimeDomainData(time);
		const out = new Float32Array(bins);
		const kMax = Math.min(bins, N >> 1);
		const step = N > 256 ? Math.floor(N / 256) : 1;
		const samples = Math.floor(N / step);
		if (!this._prevMag || this._prevMag.length !== bins)
			this._prevMag = new Float32Array(bins);
		const sm = Math.max(0, Math.min(1, this.smoothingTimeConstant));
		for (let k = 0; k < kMax; k++) {
			let re = 0, im = 0;
			const w = -2 * Math.PI * k / samples;
			for (let n = 0; n < samples; n++) {
				const s = time[n * step];
				const win = 0.5 - 0.5 * Math.cos(2 * Math.PI * n / samples);
				const a = w * n;
				re += s * win * Math.cos(a);
				im += s * win * Math.sin(a);
			}
			const mag = Math.hypot(re, im) / samples;
			const smoothed = sm * this._prevMag[k] + (1 - sm) * mag;
			this._prevMag[k] = smoothed;
			out[k] = smoothed > 1e-12 ? 20 * Math.log10(smoothed) : -120;
		}
		return out;
	}
	getFloatFrequencyData(arr) {
		const db = this._computeFreqDb(Math.min(arr.length, this.frequencyBinCount));
		for (let i = 0; i < db.length; i++)
			arr[i] = db[i];
	}
	getByteFrequencyData(arr) {
		const db = this._computeFreqDb(Math.min(arr.length, this.frequencyBinCount));
		const minD = this.minDecibels, span = (this.maxDecibels - minD) || 70;
		for (let i = 0; i < db.length; i++)
			arr[i] = Math.max(0, Math.min(255, Math.floor(255 * (db[i] - minD) / span)));
	}
}

class AudioProcessingEvent extends Event {
	constructor(type, init = {}) {
		super(type);
		this.playbackTime = init.playbackTime || 0;
		this.inputBuffer = init.inputBuffer || null;
		this.outputBuffer = init.outputBuffer || null;
	}
}

class ScriptProcessorNode extends AudioNode {
	constructor(ctx, bufferSize = 0, inCh = 2, outCh = 2) {
		super(ctx, inCh > 0 ? 1 : 0, outCh > 0 ? 1 : 0);
		let bs = bufferSize | 0;
		if (bs <= 0) bs = 2048;
		else {
			let p = 256;
			while (p < bs && p < 16384) p <<= 1;
			bs = p;
		}
		this.bufferSize = bs;
		this._inCh = Math.max(1, Math.min(32, inCh | 0 || 2));
		this._outCh = Math.max(1, Math.min(32, outCh | 0 || 2));
		this._fifoL = new Float32Array(bs);
		this._fifoR = new Float32Array(bs);
		this._fifoPos = bs;
		this._inL = new Float32Array(bs);
		this._inR = new Float32Array(bs);
		this._inPos = 0;
	}
	_onConnect() {
		this.context._addActive(this);
	}
	_onDisconnect() {
		if (!this._outputs.size && !this._paramOutputs.size)
			this.context._removeActive(this);
	}
	_process(t0, frames, sr, stamp) {
		const inp = this._mixInputs(t0, frames, sr, stamp);
		const l = new Float32Array(frames);
		const r = new Float32Array(frames);
		let done = 0;
		while (done < frames) {
			if (this._fifoPos >= this.bufferSize) {
				const inBuf = new AudioBuffer({
					numberOfChannels: this._inCh,
					length: this.bufferSize,
					sampleRate: sr,
				});
				inBuf._ch[0].set(this._inL);
				if (this._inCh > 1)
					inBuf._ch[1].set(this._inR);
				const outBuf = new AudioBuffer({
					numberOfChannels: this._outCh,
					length: this.bufferSize,
					sampleRate: sr,
				});
				const ev = new AudioProcessingEvent('audioprocess', {
					playbackTime: t0 + done / sr,
					inputBuffer: inBuf,
					outputBuffer: outBuf,
				});
				dispatch(this, ev);
				this._fifoL.set(outBuf._ch[0]);
				this._fifoR.set(this._outCh > 1 ? outBuf._ch[1] : outBuf._ch[0]);
				this._fifoPos = 0;
				this._inPos = 0;
			}
			const take = Math.min(frames - done, this.bufferSize - this._fifoPos);
			for (let i = 0; i < take; i++) {
				l[done + i] = this._fifoL[this._fifoPos + i];
				r[done + i] = this._fifoR[this._fifoPos + i];
				if (inp && this._inPos < this.bufferSize) {
					this._inL[this._inPos] = inp[0][done + i];
					this._inR[this._inPos] = inp[1][done + i];
					this._inPos++;
				}
			}
			this._fifoPos += take;
			done += take;
		}
		return [l, r];
	}
}
handlerProps(ScriptProcessorNode.prototype, ['audioprocess']);

class ChannelSplitterNode extends AudioNode {
	constructor(ctx, n = 6) {
		const c = typeof n === 'object' ? (n.numberOfOutputs ?? 6) : (n | 0 || 6);
		super(ctx, 1, c);
	}
}
class ChannelMergerNode extends AudioNode {
	constructor(ctx, n = 6) {
		const c = typeof n === 'object' ? (n.numberOfInputs ?? 6) : (n | 0 || 6);
		super(ctx, c, 1);
	}
}
class AudioListener {
	constructor(ctx) {
		this.positionX = new AudioParam(ctx, 0);
		this.positionY = new AudioParam(ctx, 0);
		this.positionZ = new AudioParam(ctx, 0);
		this.forwardX = new AudioParam(ctx, 0);
		this.forwardY = new AudioParam(ctx, 0);
		this.forwardZ = new AudioParam(ctx, -1);
		this.upX = new AudioParam(ctx, 0);
		this.upY = new AudioParam(ctx, 1);
		this.upZ = new AudioParam(ctx, 0);
	}
	setPosition(x, y, z) {
		this.positionX.value = x; this.positionY.value = y; this.positionZ.value = z;
	}
	setOrientation(x, y, z, ux, uy, uz) {
		this.forwardX.value = x; this.forwardY.value = y; this.forwardZ.value = z;
		this.upX.value = ux; this.upY.value = uy; this.upZ.value = uz;
	}
}
class PannerNode extends AudioNode {
	constructor(ctx, opts = {}) {
		super(ctx, 1, 1);
		this.panningModel = opts.panningModel || 'equalpower';
		this.distanceModel = opts.distanceModel || 'inverse';
		this.positionX = new AudioParam(ctx, opts.positionX ?? 0);
		this.positionY = new AudioParam(ctx, opts.positionY ?? 0);
		this.positionZ = new AudioParam(ctx, opts.positionZ ?? 0);
		this.orientationX = new AudioParam(ctx, opts.orientationX ?? 1);
		this.orientationY = new AudioParam(ctx, opts.orientationY ?? 0);
		this.orientationZ = new AudioParam(ctx, opts.orientationZ ?? 0);
		this.refDistance = opts.refDistance ?? 1;
		this.maxDistance = opts.maxDistance ?? 10000;
		this.rolloffFactor = opts.rolloffFactor ?? 1;
		this.coneInnerAngle = opts.coneInnerAngle ?? 360;
		this.coneOuterAngle = opts.coneOuterAngle ?? 360;
		this.coneOuterGain = opts.coneOuterGain ?? 0;
	}
	setPosition(x, y, z) {
		this.positionX.value = x; this.positionY.value = y; this.positionZ.value = z;
	}
	setOrientation(x, y, z) {
		this.orientationX.value = x; this.orientationY.value = y; this.orientationZ.value = z;
	}
}
class ConvolverNode extends AudioNode {
	constructor(ctx, opts = {}) {
		super(ctx, 1, 1);
		this.buffer = opts.buffer || null;
		this.normalize = opts.disableNormalization ? false : true;
	}
}
class IIRFilterNode extends AudioNode {
	constructor(ctx, opts = {}) {
		super(ctx, 1, 1);
		this._ff = opts.feedforward || [1];
		this._fb = opts.feedback || [1];
	}
	getFrequencyResponse(freqHz, magOut, phaseOut) {
		for (let i = 0; i < freqHz.length; i++) {
			magOut[i] = 1;
			phaseOut[i] = 0;
		}
	}
}
class MediaElementAudioSourceNode extends AudioNode {
	constructor(ctx, opts = {}) {
		super(ctx, 0, 1);
		this.mediaElement = opts.mediaElement || null;
	}
}
class MediaStreamAudioSourceNode extends AudioNode {
	constructor(ctx, opts = {}) {
		super(ctx, 0, 1);
		this.mediaStream = opts.mediaStream || null;
	}
}
class MediaStreamAudioDestinationNode extends AudioNode {
	constructor(ctx) {
		super(ctx, 1, 0);
		this.stream = null;
	}
}

class AudioWorkletProcessor {
	constructor(options) {
		this.port = options && options._port ? options._port : new MessageChannel().port1;
	}
}

class AudioWorklet {
	constructor(ctx) {
		this._ctx = ctx;
	}
	addModule(moduleURL) {
		const u = api.resolve(href, String(moduleURL)) || String(moduleURL);
		const runSrc = (src) => {
			const ctx = this._ctx;
			const registerProcessor = (name, cls) => {
				if (typeof name !== 'string' || !name)
					throw new DOMException('Invalid processor name', 'NotSupportedError');
				if (typeof cls !== 'function')
					throw new TypeError('Processor must be a constructor');
				ctx._workletProcs.set(name, cls);
			};
			const fn = new FunctionNative(
				'AudioWorkletProcessor', 'registerProcessor',
				'sampleRate', 'currentTime', 'currentFrame',
				src
			);
			fn(AudioWorkletProcessor, registerProcessor,
				ctx.sampleRate, ctx.currentTime, ctx._renderedFrames);
		};
		const local = localURL(u);
		if (local) {
			try {
				runSrc(new TextDecoder().decode(local.body));
				return Promise.resolve();
			} catch (e) {
				return Promise.reject(e);
			}
		}
		return fetch(u).then((r) => {
			if (!r.ok)
				throw new DOMException('Failed to load AudioWorklet module: HTTP ' + r.status, 'AbortError');
			return r.text();
		}).then(runSrc);
	}
}

class AudioWorkletNode extends AudioNode {
	constructor(ctx, name, opts = {}) {
		const nIn = opts.numberOfInputs ?? 1;
		const nOut = opts.numberOfOutputs ?? 1;
		super(ctx, nIn, nOut);
		const Cls = ctx._workletProcs.get(name);
		if (!Cls)
			throw new DOMException('AudioWorkletProcessor "' + name + '" not registered', 'InvalidStateError');
		const mc = new MessageChannel();
		this.port = mc.port1;
		this.parameters = new AudioParamMap();
		const descs = Array.isArray(Cls.parameterDescriptors) ? Cls.parameterDescriptors : [];
		for (const d of descs) {
			const p = new AudioParam(ctx, d.defaultValue ?? 0,
				d.minValue ?? -3.4e38, d.maxValue ?? 3.4e38, d.automationRate || 'a-rate');
			if (opts.parameterData && d.name in opts.parameterData)
				p.value = opts.parameterData[d.name];
			this.parameters.set(d.name, p);
		}
		const popts = Object.assign({}, opts, { _port: mc.port2 });
		this._proc = new Cls(popts);
		if (!this._proc.port)
			this._proc.port = mc.port2;
		this._alive = true;
		this._outCh = (opts.outputChannelCount && opts.outputChannelCount[0]) || 2;
	}
	_onConnect() {
		if (this._alive)
			this.context._addActive(this);
	}
	_onDisconnect() {
		if (!this._outputs.size && !this._paramOutputs.size)
			this.context._removeActive(this);
	}
	_process(t0, frames, sr, stamp) {
		if (!this._alive || !this._proc || typeof this._proc.process !== 'function')
			return null;
		const inp = this._mixInputs(t0, frames, sr, stamp);
		const inputs = this.numberOfInputs > 0
			? [inp ? [inp[0], inp[1]] : [new Float32Array(frames), new Float32Array(frames)]]
			: [];
		const outL = new Float32Array(frames);
		const outR = new Float32Array(frames);
		const outChs = this._outCh === 1 ? [outL] : [outL, outR];
		const outputs = this.numberOfOutputs > 0 ? [outChs] : [];
		const params = {};
		for (const [k, p] of this.parameters.entries()) {
			const arr = new Float32Array(1);
			arr[0] = p._valueAt(t0);
			params[k] = arr;
		}
		let keep = true;
		try {
			keep = this._proc.process(inputs, outputs, params);
		} catch (e) {
			dispatch(this, new ErrorEvent('processorerror', { message: String(e), error: e }));
			keep = false;
		}
		if (keep === false) {
			this._alive = false;
			this.context._removeActive(this);
		}
		return this._outCh === 1 ? [outL, new Float32Array(outL)] : [outL, outR];
	}
}
handlerProps(AudioWorkletNode.prototype, ['processorerror']);

function _decodeWavBuffer(ab) {
	if (ab.byteLength < 44)
		throw new DOMException('Invalid audio data', 'EncodingError');
	const dv = new DataView(ab);
	const tag = (o) => String.fromCharCode(
		dv.getUint8(o), dv.getUint8(o + 1), dv.getUint8(o + 2), dv.getUint8(o + 3));
	if (tag(0) !== 'RIFF' || tag(8) !== 'WAVE')
		throw new DOMException('Unsupported audio format (WAV/PCM supported)', 'EncodingError');
	let off = 12;
	let fmt = 0, nch = 0, sr = 0, bps = 0;
	let dataOff = -1, dataLen = 0;
	while (off + 8 <= ab.byteLength) {
		const id = tag(off);
		const sz = dv.getUint32(off + 4, true);
		const next = off + 8 + sz + (sz & 1);
		if (id === 'fmt ' && off + 24 <= ab.byteLength) {
			fmt = dv.getUint16(off + 8, true);
			nch = dv.getUint16(off + 10, true);
			sr = dv.getUint32(off + 12, true);
			bps = dv.getUint16(off + 22, true);
			if (fmt === 0xfffe && sz >= 40 && off + 34 <= ab.byteLength)
				fmt = dv.getUint16(off + 32, true);
		} else if (id === 'data') {
			dataOff = off + 8;
			dataLen = Math.min(sz, ab.byteLength - dataOff);
		}
		off = next;
	}
	if (dataOff < 0 || !nch || !sr || !bps || (fmt !== 1 && fmt !== 3))
		throw new DOMException('Unsupported WAV encoding', 'EncodingError');
	const bytesPerSample = bps >> 3;
	const frameBytes = bytesPerSample * nch;
	const frames = Math.floor(dataLen / frameBytes);
	if (frames < 1)
		throw new DOMException('Empty WAV data', 'EncodingError');
	const buf = new AudioBuffer({ numberOfChannels: nch, length: frames, sampleRate: sr });
	let p = dataOff;
	for (let i = 0; i < frames; i++) {
		for (let c = 0; c < nch; c++) {
			let s = 0;
			if (fmt === 3 && bps === 32) {
				s = dv.getFloat32(p, true);
			} else if (fmt === 1 && bps === 8) {
				s = (dv.getUint8(p) - 128) / 128;
			} else if (fmt === 1 && bps === 16) {
				s = dv.getInt16(p, true) / 32768;
			} else if (fmt === 1 && bps === 24) {
				let v = dv.getUint8(p) | (dv.getUint8(p + 1) << 8) | (dv.getUint8(p + 2) << 16);
				if (v & 0x800000) v |= 0xff000000;
				s = v / 8388608;
			} else if (fmt === 1 && bps === 32) {
				s = dv.getInt32(p, true) / 2147483648;
			}
			buf._ch[c][i] = s;
			p += bytesPerSample;
		}
	}
	return buf;
}

class BaseAudioContext extends EventTarget {
	constructor(sr = 44100, offline = false) {
		super();
		this._sr = Math.max(8000, Math.min(192000, Number(sr) || 44100));
		this._offline = offline;
		this._state = offline ? 'suspended' : 'running';
		this._renderedFrames = 0;
		this._stamp = 0;
		this._activeSources = new Set();
		this._workletProcs = new Map();
		this.destination = new AudioDestinationNode(this, 2);
		this.listener = new AudioListener(this);
		this.audioWorklet = new AudioWorklet(this);
	}
	get sampleRate() { return this._sr; }
	get state() { return this._state; }
	get currentTime() { return this._renderedFrames / this._sr; }
	_addActive(n) { this._activeSources.add(n); }
	_removeActive(n) { this._activeSources.delete(n); }
	createBuffer(nch, length, sampleRate) {
		return new AudioBuffer({ numberOfChannels: nch, length, sampleRate });
	}
	createBufferSource() { return new AudioBufferSourceNode(this); }
	createGain() { return new GainNode(this); }
	createOscillator() { return new OscillatorNode(this); }
	createConstantSource() { return new ConstantSourceNode(this); }
	createStereoPanner() { return new StereoPannerNode(this); }
	createBiquadFilter() { return new BiquadFilterNode(this); }
	createDelay(maxDelayTime = 1) { return new DelayNode(this, maxDelayTime); }
	createDynamicsCompressor() { return new DynamicsCompressorNode(this); }
	createWaveShaper() { return new WaveShaperNode(this); }
	createAnalyser() { return new AnalyserNode(this); }
	createScriptProcessor(bufferSize = 0, inCh = 2, outCh = 2) {
		return new ScriptProcessorNode(this, bufferSize, inCh, outCh);
	}
	createChannelSplitter(n = 6) { return new ChannelSplitterNode(this, n); }
	createChannelMerger(n = 6) { return new ChannelMergerNode(this, n); }
	createPanner() { return new PannerNode(this); }
	createConvolver() { return new ConvolverNode(this); }
	createIIRFilter(ff, fb) { return new IIRFilterNode(this, { feedforward: ff, feedback: fb }); }
	createPeriodicWave(real, imag, opts) {
		return new PeriodicWave(this, Object.assign({ real, imag }, opts));
	}
	decodeAudioData(audioData, successCb, errorCb) {
		const ab = audioData instanceof ArrayBuffer ? audioData
			: (ArrayBuffer.isView(audioData)
				? audioData.buffer.slice(audioData.byteOffset, audioData.byteOffset + audioData.byteLength)
				: null);
		return new Promise((resolve, reject) => {
			try {
				if (!ab)
					throw new TypeError('First argument must be an ArrayBuffer');
				const decoded = _decodeWavBuffer(ab);
				if (typeof successCb === 'function')
					successCb(decoded);
				resolve(decoded);
			} catch (e) {
				if (typeof errorCb === 'function')
					errorCb(e);
				reject(e);
			}
		});
	}
}
handlerProps(BaseAudioContext.prototype, ['statechange']);

class AudioContext extends BaseAudioContext {
	constructor(opts = {}) {
		super(opts && opts.sampleRate ? opts.sampleRate : 44100, false);
		this.baseLatency = 0.016;
		this.outputLatency = 0.05;
		this._hid = 0;
		this._opened = false;
		this._timer = 0;
		this._clockBase = 0;
		this._clockAt = api.now();
		this._lastPumpMs = 0;
	}
	get currentTime() {
		if (this._timer)
			return this._renderedFrames / this._sr;
		if (this._state === 'running') {
			const elapsed = Math.max(0, (api.now() - this._clockAt) / 1000);
			return this._clockBase + elapsed;
		}
		return this._clockBase;
	}
	_ensureDevice() {
		if (!this._opened && this._state !== 'closed') {
			this._opened = true;
			this._hid = api.audioOpen ? api.audioOpen(this._sr, 2) : 0;
		}
	}
	_addActive(n) {
		super._addActive(n);
		if (this._state === 'running')
			this._startPump();
	}
	_removeActive(n) {
		super._removeActive(n);
		if (this._activeSources.size === 0)
			this._stopPump();
	}
	_startPump() {
		if (this._timer || this._state !== 'running' || this._activeSources.size === 0)
			return;
		this._ensureDevice();
		const nowTime = this.currentTime;
		this._renderedFrames = Math.max(this._renderedFrames, Math.floor(nowTime * this._sr));
		this._lastPumpMs = api.now();
		this._timer = addTimer(() => this._pump(), 16, [], true);
		this._pump();
	}
	_stopPump() {
		if (!this._timer)
			return;
		timers.delete(this._timer);
		this._timer = 0;
		this._clockBase = this._renderedFrames / this._sr;
		this._clockAt = api.now();
	}
	_pump() {
		if (this._state !== 'running' || this._activeSources.size === 0) {
			this._stopPump();
			return;
		}
		const nowMs = api.now();
		let needFrames = 0;
		if (this._hid > 0 && api.audioQueued) {
			const target = Math.max(1024, Math.ceil(this._sr * 0.065));
			const queued = api.audioQueued(this._hid);
			needFrames = Math.max(0, target - queued);
		} else {
			const dtMs = Math.min(100, Math.max(16, nowMs - this._lastPumpMs));
			needFrames = Math.ceil((dtMs * this._sr) / 1000);
		}
		this._lastPumpMs = nowMs;
		const quanta = Math.min(32, Math.ceil(needFrames / WA_QUANTUM));
		for (let q = 0; q < quanta; q++) {
			if (this._activeSources.size === 0) {
				this._stopPump();
				break;
			}
			const t0 = this._renderedFrames / this._sr;
			const pair = this.destination._render(t0, WA_QUANTUM, this._sr, ++this._stamp);
			if (this._hid > 0 && api.audioWrite) {
				if (pair)
					api.audioWrite(this._hid, pair[0], pair[1], WA_QUANTUM);
				else
					api.audioWrite(this._hid, WA_SILENCE, null, WA_QUANTUM);
			}
			this._renderedFrames += WA_QUANTUM;
		}
	}
	resume() {
		if (this._state === 'closed')
			return Promise.reject(new DOMException('AudioContext is closed', 'InvalidStateError'));
		if (this._state !== 'running') {
			this._state = 'running';
			this._clockAt = api.now();
			if (this._hid > 0 && api.audioSuspend)
				api.audioSuspend(this._hid, false);
			if (this._activeSources.size > 0)
				this._startPump();
			dispatch(this, new Event('statechange'));
		}
		return Promise.resolve();
	}
	suspend() {
		if (this._state === 'closed')
			return Promise.reject(new DOMException('AudioContext is closed', 'InvalidStateError'));
		if (this._state !== 'suspended') {
			this._clockBase = this.currentTime;
			this._stopPump();
			this._state = 'suspended';
			if (this._hid > 0 && api.audioSuspend)
				api.audioSuspend(this._hid, true);
			dispatch(this, new Event('statechange'));
		}
		return Promise.resolve();
	}
	close() {
		if (this._state !== 'closed') {
			this._clockBase = this.currentTime;
			this._stopPump();
			this._state = 'closed';
			if (this._hid > 0 && api.audioClose) {
				api.audioClose(this._hid);
				this._hid = 0;
			}
			dispatch(this, new Event('statechange'));
		}
		return Promise.resolve();
	}
	getOutputTimestamp() {
		return { contextTime: this.currentTime, performanceTime: performance.now() };
	}
	createMediaElementSource(el) {
		return new MediaElementAudioSourceNode(this, { mediaElement: el });
	}
	createMediaStreamSource(stream) {
		return new MediaStreamAudioSourceNode(this, { mediaStream: stream });
	}
	createMediaStreamDestination() {
		return new MediaStreamAudioDestinationNode(this);
	}
}

class OfflineAudioCompletionEvent extends Event {
	constructor(type, init = {}) {
		super(type);
		this.renderedBuffer = init.renderedBuffer || null;
	}
}

class OfflineAudioContext extends BaseAudioContext {
	constructor(a, b, c) {
		let nch, len, sr;
		if (a && typeof a === 'object') {
			nch = a.numberOfChannels ?? 1;
			len = a.length;
			sr = a.sampleRate;
		} else {
			nch = a;
			len = b;
			sr = c;
		}
		super(sr, true);
		this._nch = Math.max(1, Math.min(32, nch | 0 || 1));
		this.length = Math.max(1, len | 0);
		this._rendering = false;
	}
	startRendering() {
		if (this._rendering)
			return Promise.reject(new DOMException('Rendering already started', 'InvalidStateError'));
		this._rendering = true;
		this._state = 'running';
		const out = new AudioBuffer({
			numberOfChannels: this._nch,
			length: this.length,
			sampleRate: this._sr,
		});
		const total = this.length;
		let pos = 0;
		while (pos < total) {
			const take = Math.min(WA_QUANTUM, total - pos);
			const t0 = pos / this._sr;
			const pair = this.destination._render(t0, take, this._sr, ++this._stamp);
			if (pair) {
				const l = pair[0], r = pair[1];
				for (let i = 0; i < take; i++) {
					out._ch[0][pos + i] = l[i];
					if (this._nch > 1)
						out._ch[1][pos + i] = r[i];
				}
			}
			pos += take;
			this._renderedFrames = pos;
		}
		this._state = 'closed';
		dispatch(this, new OfflineAudioCompletionEvent('complete', { renderedBuffer: out }));
		dispatch(this, new Event('statechange'));
		return Promise.resolve(out);
	}
	suspend() { return Promise.resolve(); }
	resume() { return Promise.resolve(); }
}
handlerProps(OfflineAudioContext.prototype, ['complete']);

const globals = {
	EventSource, ClipboardItem, MediaMetadata, MediaSession, WebAssembly,
	BaseAudioContext, AudioContext, webkitAudioContext: AudioContext,
	OfflineAudioContext, webkitOfflineAudioContext: OfflineAudioContext,
	AudioNode, AudioScheduledSourceNode, AudioDestinationNode, AudioParam,
	AudioParamMap, AudioBuffer, AudioBufferSourceNode, OscillatorNode,
	ConstantSourceNode, GainNode, StereoPannerNode, BiquadFilterNode,
	DelayNode, WaveShaperNode, DynamicsCompressorNode, AnalyserNode,
	ScriptProcessorNode, ChannelSplitterNode, ChannelMergerNode,
	PannerNode, AudioListener, ConvolverNode, IIRFilterNode, PeriodicWave,
	MediaElementAudioSourceNode, MediaStreamAudioSourceNode,
	MediaStreamAudioDestinationNode, AudioProcessingEvent,
	OfflineAudioCompletionEvent, AudioWorklet, AudioWorkletNode,
	AudioWorkletProcessor,
	window: g, self: g,
	top: topWinId && topWinId !== myWinId ? windowProxyFor(topWinId) : g,
	parent: parentWinId ? windowProxyFor(parentWinId) : g,
	frames: g, opener: null,
	frameElement: null, closed: false, length: 0, name: initialWindowName,
	status: '', origin: '', isSecureContext: true, crossOriginIsolated: !!api.coi,
	location, history, navigator, screen, visualViewport, performance, console, CSS,
	crypto, CryptoKey,
	CSSStyleSheet, CSSRule, CSSStyleRule: CSSRule, CSSMediaRule: CSSRule,
	CSSFontFaceRule: CSSRule, CSSKeyframesRule: CSSRule,
	CSSSupportsRule: CSSRule, CSSImportRule: CSSRule,
	CSSGroupingRule: CSSRule, StyleSheet: CSSStyleSheet,
	customElements, ElementInternals, CustomStateSet, NodeFilter,
	cookieStore,
	localStorage: newStorage(true),
	sessionStorage: newStorage(false),
	EventTarget, Event, CustomEvent, UIEvent, MouseEvent, PointerEvent,
	WheelEvent, KeyboardEvent, FocusEvent, InputEvent, SubmitEvent, ToggleEvent,
	ProgressEvent, AnimationEvent, TransitionEvent, ErrorEvent, CloseEvent, StorageEvent,
	PopStateEvent, HashChangeEvent,
	PromiseRejectionEvent, MessageEvent, Node, CharacterData, Text, CDATASection, Comment,
	ProcessingInstruction,
	DocumentType, DocumentFragment, ShadowRoot, Document,
	HTMLDocument: Document,
	Element, SVGElement, SVGGraphicsElement, SVGGeometryElement, SVGSVGElement,
	SVGImageElement, SVGGElement, SVGPathElement, SVGCircleElement, SVGRectElement,
	SVGLineElement, SVGPolygonElement, SVGPolylineElement, SVGTextElement,
	SVGUseElement, SVGDefsElement, SVGClipPathElement, SVGMaskElement,
	SVGSymbolElement, SVGForeignObjectElement, MathMLElement, Attr,
	DOMTokenList, DOMStringMap, CSSStyleDeclaration, DOMRect, DOMRectReadOnly,
	DOMMatrix, DOMMatrixReadOnly, CanvasRenderingContext2D,
	CanvasGradient, CanvasPattern, Path2D, ImageData, TextMetrics,
	DOMException, MessageChannel, MessagePort, BroadcastChannel, DOMStringList,
	indexedDB, IDBFactory, IDBDatabase, IDBObjectStore, IDBTransaction,
	IDBRequest, IDBOpenDBRequest, IDBKeyRange, caches, CacheStorage, Cache, DOMParser, XMLSerializer,
	TreeWalker, NodeIterator: TreeWalker, Range,
	NodeList: Array, HTMLCollection: Array, URL, URLSearchParams,
	TextEncoder, TextDecoder, Blob, File, FileReader, FileReaderSync, DataTransfer, DragEvent, ClipboardEvent, FormData, Headers, Request,
	ReadableStream, ByteLengthQueuingStrategy, CountQueuingStrategy, WebSocket, Worker,
	Response, fetch, XMLHttpRequest, XMLHttpRequestEventTarget,
	XMLHttpRequestUpload, AbortController, AbortSignal,
	Storage, ServiceWorker, ServiceWorkerRegistration, ServiceWorkerContainer,
	MutationObserver, MutationRecord, IntersectionObserver,
	IntersectionObserverEntry, ResizeObserver, ResizeObserverEntry,
	PerformanceObserver, Window, Navigator, Screen, Location, History,
	btoa, atob, getComputedStyle, matchMedia,
	devicePixelRatio: 1,
	setTimeout: (fn, d, ...a) => addTimer(fn, d, a, false),
	setInterval: (fn, d, ...a) => addTimer(fn, d, a, true),
	clearTimeout: (id) => { timers.delete(id); },
	clearInterval: (id) => { timers.delete(id); },
	setImmediate: (fn, ...a) => addTimer(fn, 0, a, false),
	clearImmediate: (id) => { timers.delete(id); },
	requestAnimationFrame: (fn) => {
		frameCallbacks.set(++frameIds, fn);
		return frameIds;
	},
	cancelAnimationFrame: (id) => { frameCallbacks.delete(id); },
	requestIdleCallback: (fn) => addTimer(() => fn({ didTimeout: false,
		timeRemaining: () => 10 }), 1, [], false),
	cancelIdleCallback: (id) => { timers.delete(id); },
	queueMicrotask: (fn) => {
		THEN.call(RESOLVED, () => {
			try {
				fn();
			} catch (e) {
				report(e);
			}
		});
	},
	structuredClone: (v) => decodeTransferData(api.cloneValue(encodeTransferData(v, null)), null),
	reportError: report,
	alert: (m) => api.message(3, str(m === undefined ? '' : m)),
	confirm: (m) => api.confirm ? !!api.confirm(str(m === undefined ? '' : m)) : true,
	prompt: (m, d) => api.prompt ? api.prompt(str(m === undefined ? '' : m), d === undefined ? '' : str(d)) : null,
	print: () => {},
	focus: () => {},
	blur: () => {},
	stop: () => {},
	open: (url, target) => {
		const raw = (url === undefined || url === null) ? '' : String(url);
		const resolved = raw ? (api.resolve(href, raw) || raw) : 'about:blank';
		if (target === undefined || target === null || String(target) === '' || newWindow(String(target))) {
			const wid = api.winOpen ? api.winOpen(resolved) : 0;
			return wid ? windowProxyFor(wid) : null;
		}
		if (raw)
			navigate(raw, false);
		return g;
	},
	close: () => { if (api.winClose) api.winClose(0); },
	postMessage: (data, targetOrigin, transfer) => {
		const [to, xfer] = parsePostArgs(targetOrigin, transfer);
		if (to !== '*' && to !== '/' && to !== location.origin) {
			try {
				if (new URL(to).origin !== location.origin)
					return;
			} catch (e) {
				return;
			}
		}
		const ports = [];
		if (xfer && typeof xfer[Symbol.iterator] === 'function') {
			for (const item of xfer)
				if (item instanceof MessagePort)
					ports.push(item);
		}
		addTimer(() => dispatch(g, new MessageEvent('message',
			{ data, origin: location.origin, source: g, ports })), 0, [], false);
	},
	getSelection: () => selection,
	scrollTo: (x, y) => {
		if (typeof x === 'object' && x)
			api.scroll(x.left || 0, x.top || 0);
		else
			api.scroll(+x || 0, +y || 0);
	},
	scrollBy: (x, y) => {
		const v = api.viewport();
		if (typeof x === 'object' && x)
			api.scroll(v[2] + (x.left || 0), v[3] + (x.top || 0));
		else
			api.scroll(v[2] + (+x || 0), v[3] + (+y || 0));
	},
};
/* MediaSource only with a media extension (FFmpeg's plays it), asked
 * without loading it: most pages never play anything */
if (api.mediaPresent())
	Object.assign(globals, { MediaSource, SourceBuffer, SourceBufferList });
globals.TimeRanges = TimeRanges;
globals.scroll = globals.scrollTo;
globals.origin = (() => {
	try {
		return new URL(href).origin;
	} catch (e) {
		return 'null';
	}
})();

/* addEventListener(...) called bare: this is undefined there, the
 * global object for browsers (Anubis's worker, pages' load listeners) */
for (const k of ['addEventListener', 'removeEventListener', 'dispatchEvent'])
	Object.defineProperty(g, k, { value: EventTarget.prototype[k].bind(g),
		writable: true, configurable: true });

/* A worker's global scope: what does not need a document */
/*
 * The API is JavaScript here, native code in browsers: scripts that
 * look for an API an extension patched (ad and bot checks) read
 * Function.prototype.toString for "[native code]". linuxize.com sent
 * its readers to an error page. Every function reachable from the
 * globals once they are set (getters are not called) answers as a
 * native one; the page's own functions show their source.
 */
function nativeLook() {
	const seen = new Set(), todo = [g];
	const fnString = Function.prototype.toString;

	while (todo.length) {
		const o = todo.pop();
		if (o === null || (typeof o !== 'object' &&
		    typeof o !== 'function') || seen.has(o))
			continue;
		seen.add(o);
		if (typeof o === 'function')
			natives.add(o);
		for (const k of Reflect.ownKeys(o)) {
			const d = Object.getOwnPropertyDescriptor(o, k);
			if (d)
				todo.push(d.value, d.get, d.set);
		}
		todo.push(Object.getPrototypeOf(o));
	}
	Object.defineProperty(Function.prototype, 'toString', {
		value: { toString() {
			return natives.has(this) ? 'function ' + this.name +
				'() { [native code] }' : fnString.call(this);
		} }.toString, writable: true, configurable: true });
	natives.add(Function.prototype.toString);
}

if (api.worker) {
	class WorkerGlobalScope extends EventTarget {}
	class DedicatedWorkerGlobalScope extends WorkerGlobalScope {}
	class ServiceWorkerGlobalScope extends WorkerGlobalScope {}
	class WorkerLocation {}
	const u = new URL(href);
	const wloc = Object.create(WorkerLocation.prototype);
	for (const k of ['href', 'origin', 'protocol', 'host', 'hostname',
		'port', 'pathname', 'search', 'hash'])
		Object.defineProperty(wloc, k, { value: u[k], enumerable: true });
	Object.defineProperty(wloc, 'toString', { value: () => u.href });
	const w = {
		self: g, location: wloc, name: '', WorkerGlobalScope,
		WorkerLocation,
		WorkerNavigator: Navigator,
		importScripts: (...urls) => {
			/* script.c runs them: their text stays there */
			for (const s of urls) {
				const a = api.resolve(href, String(s)) || String(s);
				if (!api.importScript(a))
					throw new DOMException('importScripts: cannot ' +
						'load ' + a, 'NetworkError');
			}
		},
	};
	if (!api.serviceWorker) {
		w.DedicatedWorkerGlobalScope = DedicatedWorkerGlobalScope;
		w.postMessage = (data, transfer) => {
			const xfer = unwrapTransfer(transfer);
			const portMap = new Map();
			const pids = extractTransferPorts(xfer, true, portMap);
			const payload = encodeTransferData(data, portMap);
			api.workerPost(0, payload, pids);
		};
		w.close = () => api.workerStop(0);
	}
	if (api.serviceWorker) {
		w.ServiceWorkerGlobalScope = ServiceWorkerGlobalScope;
		w.ExtendableEvent = ExtendableEvent;
		w.FetchEvent = FetchEvent;
		w.ExtendableMessageEvent = ExtendableMessageEvent;
		let _swClientUrl = api.swClientUrl || api.swScope || (u.origin + '/');
		let _swClientId = 'client-1';
		let _swSkipped = false;
		class Client {
			constructor(id, url) {
				this.id = id;
				this.url = url;
				this.type = 'window';
				this.frameType = 'top-level';
			}
			postMessage(data, transfer) {
				const xfer = unwrapTransfer(transfer);
				const portMap = new Map();
				const pids = extractTransferPorts(xfer, true, portMap);
				const payload = encodeTransferData({ __tgs_sw: 'sw_msg', data }, portMap);
				api.workerPost(0, payload, pids);
			}
		}
		class WindowClient extends Client {
			constructor(id, url) {
				super(id, url);
				this.visibilityState = 'visible';
				this.focused = true;
			}
			focus() { return Promise.resolve(this); }
			navigate(url) { return Promise.resolve(this); }
		}
		class Clients {
			get(id) {
				return Promise.resolve(String(id) === _swClientId
					? new WindowClient(_swClientId, _swClientUrl) : undefined);
			}
			matchAll() {
				return Promise.resolve([new WindowClient(_swClientId, _swClientUrl)]);
			}
			claim() {
				api.workerPost(0, encodeTransferData({ __tgs_sw: 'claim' }, null), []);
				return Promise.resolve();
			}
			openWindow() { return Promise.resolve(null); }
		}
		const swClients = new Clients();
		const swReg = {
			scope: api.swScope || _swDefaultScope(href),
			active: { scriptURL: href, state: 'activated' },
			installing: null,
			waiting: null,
			updateViaCache: 'imports',
			update: () => Promise.resolve(),
			unregister: () => {
				api.workerPost(0, encodeTransferData({ __tgs_sw: 'unregister' }, null), []);
				return Promise.resolve(true);
			},
		};
		w.Client = Client;
		w.WindowClient = WindowClient;
		w.Clients = Clients;
		w.clients = swClients;
		w.registration = swReg;
		w.skipWaiting = () => { _swSkipped = true; return Promise.resolve(); };
		_swWorkerDispatch = (msg, ports) => {
			if (!msg || typeof msg !== 'object' || !msg.__tgs_sw) {
				dispatch(g, new ExtendableMessageEvent('message', {
					data: msg, origin: u.origin, ports,
				}));
				return;
			}
			if (msg.__tgs_sw === 'lifecycle') {
				if (msg.clientUrl) _swClientUrl = msg.clientUrl;
				const ev = new ExtendableEvent(msg.phase);
				try {
					dispatch(g, ev);
				} catch (e) {
					report(e);
				}
				Promise.all(ev._promises).then(() => {
					api.workerPost(0, encodeTransferData({
						__tgs_sw: 'lifecycle_done', id: msg.id, ok: true, skipped: _swSkipped,
					}, null), []);
				}, (err) => {
					report(err);
					api.workerPost(0, encodeTransferData({
						__tgs_sw: 'lifecycle_done', id: msg.id, ok: false,
					}, null), []);
				});
				return;
			}
			if (msg.__tgs_sw === 'fetch') {
				const init = {
					method: msg.method || 'GET',
					headers: msg.headers || [],
					credentials: msg.credentials || 'same-origin',
					mode: msg.mode || 'cors',
				};
				if (msg.body && msg.method !== 'GET' && msg.method !== 'HEAD')
					init.body = msg.body;
				const req = new Request(msg.url, init);
				const ev = new FetchEvent('fetch', { request: req, clientId: msg.clientId || _swClientId });
				try {
					dispatch(g, ev);
				} catch (e) {
					report(e);
				}
				if (!ev._responded || !ev._responsePromise) {
					api.workerPost(0, encodeTransferData({
						__tgs_sw: 'fetch_res', id: msg.id, handled: false,
					}, null), []);
					return;
				}
				ev._responsePromise.then((resp) => {
					if (!resp || typeof resp !== 'object') {
						api.workerPost(0, encodeTransferData({
							__tgs_sw: 'fetch_res', id: msg.id, handled: false,
						}, null), []);
						return;
					}
					const hdrs = [];
					if (resp.headers && typeof resp.headers.forEach === 'function')
						resp.headers.forEach((v, k) => hdrs.push([String(k), String(v)]));
					const pBuf = typeof resp.arrayBuffer === 'function'
						? resp.arrayBuffer() : Promise.resolve(new ArrayBuffer(0));
					return Promise.resolve(pBuf).then((buf) => {
						const ab = buf instanceof ArrayBuffer ? buf :
							(ArrayBuffer.isView(buf)
								? buf.buffer.slice(buf.byteOffset, buf.byteOffset + buf.byteLength)
								: new ArrayBuffer(0));
						api.workerPost(0, encodeTransferData({
							__tgs_sw: 'fetch_res',
							id: msg.id,
							handled: true,
							status: typeof resp.status === 'number' ? resp.status : 200,
							statusText: resp.statusText || '',
							headers: hdrs,
							body: ab,
							url: resp.url || msg.url,
						}, null), []);
					});
				}).catch((err) => {
					report(err);
					api.workerPost(0, encodeTransferData({
						__tgs_sw: 'fetch_res', id: msg.id, handled: false,
					}, null), []);
				});
				return;
			}
			if (msg.__tgs_sw === 'client_msg') {
				if (msg.clientUrl) _swClientUrl = msg.clientUrl;
				if (msg.clientId) _swClientId = msg.clientId;
				const src = new WindowClient(_swClientId, _swClientUrl);
				dispatch(g, new ExtendableMessageEvent('message', {
					data: msg.data, origin: msg.origin || u.origin, source: src, ports,
				}));
			}
		};
	}
	for (const k of ['navigator', 'performance', 'console', 'crypto',
		'CryptoKey',
		'isSecureContext', 'crossOriginIsolated', 'origin',
		'EventTarget', 'Event', 'CustomEvent', 'ErrorEvent', 'CloseEvent',
		'MessageEvent', 'ProgressEvent', 'DOMException',
		'MessageChannel', 'MessagePort', 'BroadcastChannel', 'DOMStringList',
		'indexedDB', 'IDBFactory', 'IDBDatabase', 'IDBObjectStore', 'IDBTransaction',
		'IDBRequest', 'IDBOpenDBRequest', 'IDBKeyRange', 'caches', 'CacheStorage', 'Cache', 'URL', 'URLSearchParams',
		'TextEncoder', 'TextDecoder', 'Blob', 'File', 'FileReader', 'FileReaderSync', 'FormData',
		'Headers', 'Request', 'Response', 'ReadableStream',
		'ByteLengthQueuingStrategy', 'CountQueuingStrategy', 'WebSocket', 'Worker', 'fetch',
		'XMLHttpRequest', 'XMLHttpRequestEventTarget',
		'XMLHttpRequestUpload', 'AbortController', 'AbortSignal', 'btoa',
		'atob', 'setTimeout', 'setInterval', 'clearTimeout',
		'clearInterval', 'queueMicrotask', 'structuredClone',
		'WebAssembly', 'reportError'])
		w[k] = globals[k];
	for (const k of Object.keys(w))
		Object.defineProperty(g, k, { value: w[k], writable: true,
			configurable: true, enumerable: false });
	handlerProps(g, api.serviceWorker
		? ['install', 'activate', 'fetch', 'message', 'messageerror',
			'error', 'unhandledrejection', 'rejectionhandled', 'push', 'sync']
		: ['message', 'error', 'messageerror',
			'unhandledrejection', 'rejectionhandled']);
	Object.setPrototypeOf(g, api.serviceWorker
		? ServiceWorkerGlobalScope.prototype
		: DedicatedWorkerGlobalScope.prototype);
	nativeLook();
	g.EventSource = EventSource;
	return;
}
for (const k of Object.keys(globals))
	Object.defineProperty(g, k, { value: globals[k], writable: true,
		configurable: true, enumerable: false });
/*
 * Named access on the window (HTML 7.3.3): an element by its id, a
 * form or an image by its name, as a global (`<div id=out>` then
 * `out.textContent = ...`, old pages count on it). Properties defined
 * ahead on an object of the window's prototype chain, before each
 * script and each event: a proxy there would make every unknown name
 * undefined, where scripts expect a ReferenceError.
 */
Object.defineProperty(g, 'length', {
	get: () => api.frameCount ? api.frameCount(0) : 0,
	configurable: true,
});
let openerOverride = undefined;
Object.defineProperty(g, 'opener', {
	get: () => {
		if (openerOverride !== undefined)
			return openerOverride;
		const oid = api.winOpener ? api.winOpener() : 0;
		return oid ? windowProxyFor(oid) : null;
	},
	set: (v) => { openerOverride = v; },
	configurable: true,
});
const namedProps = Object.create(Object.getPrototypeOf(Window.prototype));
Object.setPrototypeOf(Window.prototype, namedProps);
let namedGen = -1;
let namedFrames = 0;
api.names = function () {
	const gen = api.gen();
	if (gen === namedGen)
		return;
	namedGen = gen;
	document.forms;		/* the forms' controls by name: form.q */
	const fcnt = api.frameCount ? api.frameCount(0) : 0;
	for (let i = namedFrames; i < fcnt; i++) {
		const idx = i;
		Object.defineProperty(namedProps, String(idx), {
			get() {
				const cid = api.frameLookup ?
					api.frameLookup(0, null, idx) : 0;
				return cid ? windowProxyFor(cid) : undefined;
			},
			configurable: true,
		});
	}
	if (fcnt > namedFrames)
		namedFrames = fcnt;
	for (const n of api.ids()) {
		if (n in g)
			continue;
		Object.defineProperty(namedProps, n, {
			get() {
				const ifr = document.querySelector('iframe[name="' +
					CSS.escape(n) + '"]');
				if (ifr)
					return ifr.contentWindow;
				return document.getElementById(n) ||
					document.querySelector('form[name="' +
					CSS.escape(n) + '"], img[name="' +
					CSS.escape(n) + '"]') || undefined;
			},
			/* foo = 1 without var: a global of the page's own */
			set(v) {
				Object.defineProperty(g, n, { value: v,
					writable: true, configurable: true,
					enumerable: true });
			},
			configurable: true });
	}
};

/* location = url navigates; the property stays the Location object */
Object.defineProperty(g, 'location', { get: () => location,
	set(v) { location.href = v; }, configurable: true });
/* Object.prototype.toString.call(x) names the interface: libraries
 * tell a URLSearchParams, a FormData or a Blob from a plain object by
 * it (axios sent the first as JSON) */
for (const k of Object.keys(globals)) {
	const c = globals[k];
	/* our own classes only: NodeList is Array here, and a tag on
	 * Array.prototype named every array a NodeList */
	if (typeof c === 'function' && /^[A-Z]/.test(k) && c.prototype &&
	    !Object.prototype.hasOwnProperty.call(c.prototype,
	    Symbol.toStringTag) &&
	    Object.prototype.toString.call(c.prototype) === '[object Object]' &&
	    Object.getPrototypeOf(c.prototype) !== null && c !== Date)
		Object.defineProperty(c.prototype, Symbol.toStringTag,
			{ value: k, configurable: true });
}
Object.defineProperty(g, Symbol.toStringTag, { value: 'Window',
	configurable: true });
/* elements: their own interface (HTMLDivElement), found by its name
 * among the globals */
Object.defineProperty(Element.prototype, Symbol.toStringTag, {
	get() {
		for (let p = Object.getPrototypeOf(this); p && p !== Object.prototype;
		     p = Object.getPrototypeOf(p)) {
			const n = p.constructor && p.constructor.name;
			if (n && g[n] === p.constructor)
				return n;
		}
		return 'Element';
	}, configurable: true });
for (const [k, i] of [['innerWidth', 0], ['innerHeight', 1],
	['outerWidth', 0], ['outerHeight', 1], ['scrollX', 2], ['scrollY', 3],
	['pageXOffset', 2], ['pageYOffset', 3]])
	Object.defineProperty(g, k, { get: () => api.viewport()[i],
		set() {}, configurable: true });
Object.defineProperty(g, 'screenX', { value: 0, writable: true });
Object.defineProperty(g, 'screenY', { value: 0, writable: true });
Object.defineProperty(g, 'event', { value: undefined, writable: true });
Object.defineProperty(g, 'globalThis', { value: g, writable: true });
for (const ev of ['load', 'unload', 'beforeunload', 'resize', 'scroll',
	'error', 'message', 'popstate', 'hashchange', 'click', 'keydown',
	'keyup', 'focus', 'blur', 'online', 'offline', 'pageshow',
	'pagehide', 'storage', 'DOMContentLoaded', 'mousemove', 'mouseup',
	'mousedown', 'wheel', 'visibilitychange', 'unhandledrejection'])
	Object.defineProperty(g, 'on' + ev.toLowerCase(), {
		get() { return (g[HANDLERS] && g[HANDLERS][ev]) || null; },
		set(v) {
			(g[HANDLERS] || (g[HANDLERS] = Object.create(null)))[ev] =
				typeof v === 'function' ? v : null;
		},
		configurable: true,
	});
Object.setPrototypeOf(g, Window.prototype);

/* Constructors of elements */
g.Image = function Image(w, h) {
	const el = document.createElement('img');
	if (w !== undefined)
		el.width = w;
	if (h !== undefined)
		el.height = h;
	return el;
};
g.Image.prototype = HTMLImageElement.prototype;
g.Option = function Option(text = '', value, dflt, selected) {
	const el = document.createElement('option');
	el.text = text;
	if (value !== undefined)
		el.value = value;
	if (dflt)
		el.setAttribute('selected', '');
	if (selected)
		el.selected = true;
	return el;
};
g.Option.prototype = HTMLOptionElement.prototype;
g.Audio = function Audio(src) {
	const el = document.createElement('audio');
	if (src !== undefined)
		el.src = src;
	return el;
};
g.Audio.prototype = HTMLAudioElement.prototype;
nativeLook();

/*
 * CSP without 'unsafe-eval': eval(), Function() and the constructors
 * of async and generator functions throw an EvalError, as in
 * browsers (QuickJS has no hook: the page's are replaced, the engine
 * keeps its own). instanceof Function still holds.
 */
function lockEval() {
	const refuse = () => {
		api.csp(3, null, null);	/* said on the console */
		throw new EvalError('Refused to evaluate a string as ' +
			'JavaScript: \'unsafe-eval\' is not allowed by the ' +
			'Content Security Policy');
	};
	const lock = (F) => {
		const f = function () { refuse(); };
		Object.defineProperty(f, 'name', { value: F.name });
		Object.defineProperty(f, 'length', { value: 1 });
		f.prototype = F.prototype;
		Object.defineProperty(F.prototype, 'constructor', { value: f,
			writable: true, configurable: true });
		return f;
	};
	/* 'eval' names no function in strict code: named after */
	const ev = function (x) {
		if (typeof x !== 'string')
			return x;
		refuse();
	};
	Object.defineProperty(ev, 'name', { value: 'eval' });
	Object.defineProperty(g, 'eval', { value: ev, writable: true,
		configurable: true });
	Object.defineProperty(g, 'Function', { value: lock(FunctionNative),
		writable: true, configurable: true });
	lock(Object.getPrototypeOf(async function () {}).constructor);
	lock(Object.getPrototypeOf(function* () {}).constructor);
	lock(Object.getPrototypeOf(async function* () {}).constructor);
}

/* The document object: the wrapper C made for the document node */
api.setDocument = function (d) {
	document = d;
	if (_swContainer)
		_swContainer._hydrate();
	if (!api.csp(3, null, null, true))
		lockEval();
	Object.defineProperty(g, 'document', { value: d, writable: false,
		configurable: true, enumerable: true });
	/* import maps: "imports" and "scopes", normalizing URL-like keys */
	const normKey = (k, base) => {
		if (k.startsWith('/') || k.startsWith('./') || k.startsWith('../')) {
			try { return new URL(k, base).href; } catch (e) { return k; }
		}
		try { return new URL(k).href; } catch (e) { return k; }
	};
	const addEntries = (obj, base, scope) => {
		if (!obj || typeof obj !== 'object')
			return;
		for (const k of Object.keys(obj)) {
			const v = obj[k];
			if (typeof v !== 'string')
				continue;
			const nk = normKey(k, base);
			let nv;
			try { nv = new URL(v, base).href; } catch (e) { continue; }
			if (nk.endsWith('/') && !nv.endsWith('/'))
				continue;
			api.mapModule(nk, nv, scope);
		}
	};
	for (const s of query(d, 'script[type=importmap i]', 0)) {
		try {
			const j = JSON.parse(textOf(s));
			if (!j || typeof j !== 'object')
				continue;
			const base = d.baseURI;
			if (j.imports)
				addEntries(j.imports, base, '');
			if (j.scopes && typeof j.scopes === 'object') {
				for (const sk of Object.keys(j.scopes)) {
					let nsk;
					try { nsk = new URL(sk, base).href; } catch (e) { continue; }
					addEntries(j.scopes[sk], base, nsk);
				}
			}
		} catch (e) {
			report(e);
		}
	}
};

})(__soie);

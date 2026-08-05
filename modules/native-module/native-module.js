function loadNativeModule(name) {
  return globalThis.loadNativeModule(name);
}

function wrapNativeModule(internals) {
  const exports = {};
  const reserved = {
    export: true,
    emit: true,
    addListener: true,
    removeListener: true,
  };
  for (const key of Object.keys(internals)) {
    if (!key.startsWith('__')) {
      exports[key] = internals[key];
    }
  }
  exports.addListener = function (event, fn) {
    if (typeof event !== 'string' || typeof fn !== 'function') {
      throw new TypeError(
        'addListener(event, fn) requires a string and function',
      );
    }
    internals.__addListener(event, fn);
  };
  exports.removeListener = function (event, fn) {
    if (typeof event !== 'string' || typeof fn !== 'function') {
      throw new TypeError(
        'removeListener(event, fn) requires a string and function',
      );
    }
    internals.__removeListener(event, fn);
  };
  exports.emit = function (event, payload) {
    if (typeof event !== 'string') {
      throw new TypeError('emit(event, payload) requires a string event');
    }
    internals.__emitToNative(event, payload);
  };
  exports.export = function (name, fn) {
    if (typeof name !== 'string' || typeof fn !== 'function') {
      throw new TypeError('export(name, fn) requires a string and function');
    }
    if (Object.prototype.hasOwnProperty.call(reserved, name) ||
        name.startsWith('__')) {
      throw new TypeError('reserved export name');
    }
    internals.__exportJs(name, fn);
  };
  return exports;
}

function loadNativeModuleWrapped(name) {
  return wrapNativeModule(loadNativeModule(name));
}

export { loadNativeModuleWrapped as loadNativeModule };

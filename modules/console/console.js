import { loadNativeModule } from '../native-module/native-module.js';

const { write } = loadNativeModule('console');

function stringify(value) {
  if (typeof value === 'string') return value;
  if (typeof value === 'undefined') return 'undefined';
  if (value === null) return 'null';
  try {
    return String(value);
  } catch (error) {
    return '[unprintable]';
  }
}

function writeArgs(fd, args) {
  const parts = [];
  for (let index = 0; index < args.length; index++) {
    parts.push(stringify(args[index]));
  }
  write(fd, parts.join(' '));
}

export function log(...args) {
  writeArgs(1, args);
}

export function info(...args) {
  writeArgs(1, args);
}

export function debug(...args) {
  writeArgs(1, args);
}

export function warn(...args) {
  writeArgs(2, args);
}

export function error(...args) {
  writeArgs(2, args);
}

const consoleObject = { log, info, debug, warn, error };
export default consoleObject;

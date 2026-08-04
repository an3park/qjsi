#include "internal.h"

#include <stdio.h>
#include <string.h>

static const char qjsi_console_bootstrap[] =
    "(function (internals) {\n"
    "  function stringify(value) {\n"
    "    if (typeof value === 'string') return value;\n"
    "    if (typeof value === 'undefined') return 'undefined';\n"
    "    if (value === null) return 'null';\n"
    "    try {\n"
    "      return String(value);\n"
    "    } catch (error) {\n"
    "      return '[unprintable]';\n"
    "    }\n"
    "  }\n"
    "  function write(fd, args) {\n"
    "    var parts = [];\n"
    "    for (var index = 0; index < args.length; index++) {\n"
    "      parts.push(stringify(args[index]));\n"
    "    }\n"
    "    internals.write(fd, parts.join(' '));\n"
    "  }\n"
    "  var consoleObject = {\n"
    "    log: function () { write(1, arguments); },\n"
    "    info: function () { write(1, arguments); },\n"
    "    debug: function () { write(1, arguments); },\n"
    "    warn: function () { write(2, arguments); },\n"
    "    error: function () { write(2, arguments); }\n"
    "  };\n"
    "  globalThis.console = consoleObject;\n"
    "  globalThis.print = function () { write(1, arguments); };\n"
    "})(__qjsi_internals);\n";

static JSValue qjsi_console_write(
    JSContext *context,
    JSValueConst this_value,
    int argc,
    JSValueConst *argv) {
    (void)this_value;
    int32_t fd = 1;
    if (argc >= 1) {
        if (JS_ToInt32(context, &fd, argv[0]) < 0) {
            return JS_EXCEPTION;
        }
    }
    FILE *stream = fd == 2 ? stderr : stdout;
    if (argc >= 2) {
        const char *text = JS_ToCString(context, argv[1]);
        if (text == NULL) {
            return JS_EXCEPTION;
        }
        fputs(text, stream);
        JS_FreeCString(context, text);
    }
    fputc('\n', stream);
    fflush(stream);
    return JS_UNDEFINED;
}

qjsi_status_t qjsi_console_install(qjsi_runtime_t *runtime) {
    JSValue internals = JS_NewObject(runtime->context);
    if (JS_IsException(internals)) {
        qjsi_internal_capture_exception(runtime);
        return QJSI_ERROR_JS_EXCEPTION;
    }

    JSValue write = JS_NewCFunction(
        runtime->context, qjsi_console_write, "write", 2);
    if (JS_IsException(write)) {
        JS_FreeValue(runtime->context, internals);
        qjsi_internal_capture_exception(runtime);
        return QJSI_ERROR_JS_EXCEPTION;
    }
    if (JS_SetPropertyStr(runtime->context, internals, "write", write) < 0) {
        JS_FreeValue(runtime->context, internals);
        qjsi_internal_capture_exception(runtime);
        return QJSI_ERROR_JS_EXCEPTION;
    }

    return qjsi_native_module_run_bootstrap(
        runtime,
        internals,
        "<qjsi:console>",
        qjsi_console_bootstrap,
        NULL);
}

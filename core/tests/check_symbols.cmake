execute_process(
    COMMAND "${NM}" -g --defined-only "${LIBRARY}"
    RESULT_VARIABLE result
    OUTPUT_VARIABLE symbols
    ERROR_VARIABLE error
)

if(NOT result EQUAL 0)
    message(FATAL_ERROR "Could not inspect QJSI symbols: ${error}")
endif()

if(NOT symbols MATCHES "qjsi_runtime_create")
    message(FATAL_ERROR "QJSI public symbols are missing from ${LIBRARY}")
endif()

if(NOT symbols MATCHES "qjsi_runtime_pump" OR
   NOT symbols MATCHES "qjsi_runtime_next_deadline")
    message(FATAL_ERROR "QJSI runtime pump symbols are missing from ${LIBRARY}")
endif()

if(NOT symbols MATCHES "qjsi_worker_script_request_resolve" OR
   NOT symbols MATCHES "qjsi_worker_script_request_reject")
    message(FATAL_ERROR "QJSI worker script settle symbols are missing from ${LIBRARY}")
endif()

if(NOT symbols MATCHES "qjsi_eval_module")
    message(FATAL_ERROR "QJSI module eval symbol is missing from ${LIBRARY}")
endif()

if(NOT symbols MATCHES "qjsi_runtime_has_pending_work")
    message(FATAL_ERROR "QJSI pending-work symbol is missing from ${LIBRARY}")
endif()

if(NOT symbols MATCHES "qjsi_runtime_register_native_module")
    message(FATAL_ERROR "QJSI native module symbols are missing from ${LIBRARY}")
endif()

if(NOT symbols MATCHES "qjsi_native_modules_install")
    message(FATAL_ERROR "QJSI native modules install symbol is missing from ${LIBRARY}")
endif()

if(NOT symbols MATCHES "qjsi_runtime_load_native_module")
    message(FATAL_ERROR "QJSI load native module symbol is missing from ${LIBRARY}")
endif()

if(NOT symbols MATCHES "qjsi_native_module_create" OR
   NOT symbols MATCHES "qjsi_native_module_export_function" OR
   NOT symbols MATCHES "qjsi_native_module_export_async" OR
   NOT symbols MATCHES "qjsi_native_module_on" OR
   NOT symbols MATCHES "qjsi_native_module_emit" OR
   NOT symbols MATCHES "qjsi_native_module_call" OR
   NOT symbols MATCHES "qjsi_native_module_call_async" OR
   NOT symbols MATCHES "qjsi_native_deferred_resolve" OR
   NOT symbols MATCHES "qjsi_native_deferred_reject")
    message(FATAL_ERROR "QJSI bidirectional native module symbols are missing from ${LIBRARY}")
endif()

if(symbols MATCHES "[ \t]_?JS_[A-Za-z0-9_]+")
    message(FATAL_ERROR "QuickJS symbols leaked into the QJSI core archive")
endif()

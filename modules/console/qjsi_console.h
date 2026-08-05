#ifndef QJSI_CONSOLE_H
#define QJSI_CONSOLE_H

#include <qjsi/qjsi.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Registers the minimal native console module: loadNativeModule('console')
 * returns { write(fd, text) }. Import modules/console/console.js for log/warn/
 * error wrappers.
 */
qjsi_status_t qjsi_console_install(qjsi_runtime_t *runtime);

#ifdef __cplusplus
}
#endif

#endif

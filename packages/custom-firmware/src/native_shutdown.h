#ifndef A5K_NATIVE_SHUTDOWN_H
#define A5K_NATIVE_SHUTDOWN_H

typedef void *(*shutdown_resolve_fn)(const char *library, const char *name);
typedef int (*shutdown_receive_fn)(unsigned queue, void **message, int timeout);
typedef int (*shutdown_release_fn)(unsigned queue, void *message);

void native_shutdown_set_nonce(const char *nonce);
int native_shutdown_mechanical_refused(void);
unsigned native_shutdown_verified_return(void);
int native_shutdown_arm(shutdown_resolve_fn resolve, shutdown_release_fn release);
void native_shutdown_service(shutdown_receive_fn receive, shutdown_release_fn release);

#endif

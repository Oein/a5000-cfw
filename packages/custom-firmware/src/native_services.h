#ifndef A5K_NATIVE_SERVICES_H
#define A5K_NATIVE_SERVICES_H

/* Service modules of the stock table in libIMDB.so, for the im.elf-free host.
 * Only members on the allow list in native_services.c are ever loaded. */

/* Start the services stock brings up before appFw. Returns the number started. */
int native_services_start(void);
/* USB waits until the UI reports that its Mass Storage start gate is installed. */
typedef int (*storage_gate_fn)(void);
void native_services_set_storage_gate(storage_gate_fn gate);
void native_services_poll_usb(void);
/* Stock launcher requests 0x940021 / 0x940022. Return 0 or the stock error code. */
int native_services_load(unsigned member, unsigned user);
int native_services_unload(unsigned member, unsigned user);
/* Call the suspend entry of every started service, in reverse order. */
void native_services_suspend(int mode);

#endif

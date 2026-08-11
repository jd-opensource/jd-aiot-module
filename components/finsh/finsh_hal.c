#include <stdio.h>
#include <unistd.h>
#include <fcntl.h>

#include "driver/uart.h"
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"

char rt_hw_console_getchar(void)
{
    static int u_init = 0;
    if (!u_init) {
        u_init = 1;
        usb_serial_jtag_driver_config_t cfg = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
        usb_serial_jtag_driver_install(&cfg);
        usb_serial_jtag_vfs_use_driver();
    }

    return getchar();
}

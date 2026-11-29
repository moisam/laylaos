/* 
 *    Programmed By: Mohammed Isam [mohammed_isam1984@yahoo.com]
 *    Copyright 2021, 2022, 2023, 2024, 2025, 2026 (c)
 * 
 *    file: module.c
 *    This file is part of LaylaOS.
 *
 *    LaylaOS is free software: you can redistribute it and/or modify
 *    it under the terms of the GNU General Public License as published by
 *    the Free Software Foundation, either version 3 of the License, or
 *    (at your option) any later version.
 *
 *    LaylaOS is distributed in the hope that it will be useful,
 *    but WITHOUT ANY WARRANTY; without even the implied warranty of
 *    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *    GNU General Public License for more details.
 *
 *    You should have received a copy of the GNU General Public License
 *    along with LaylaOS.  If not, see <http://www.gnu.org/licenses/>.
 */    

/**
 *  \file module.c
 *
 * ACPICA module entry and exit points.
 */

#define MODULE
#define KQUEUE_DEFINE_INLINES   1
#define KQUEUE_SIZE             KEY_BUF_SIZE
#include <kernel/modules.h>
#include <kernel/acpi.h>
//#include <acpi/actypes.h>
#include <kernel/io.h>
#include <kernel/pci.h>
#include <kernel/smp.h>
#include <kernel/apic.h>
#include <kernel/ioapic.h>
#include <kernel/kbd.h>
#include <kernel/kqueue.h>
#include <kernel/keycodes.h>
#include "acpi.h"


MODULE_NAME("ACPICA")
MODULE_DESCRIPTION("ACPICA interface module")
MODULE_AUTHOR("Mohammed Isam <mohammed_isam1984@yahoo.com>")

/* definition from include/acpi/actypes.h */
typedef unsigned int                    UINT32;
typedef UINT32                          ACPI_STATUS;    /* All ACPI Exceptions */


/* stuff for resetting the machine */
struct GenericAddressStructure ResetReg;
uint8_t  ResetValue;

/* cached table copies */
void *rsdp_copy = 0;
void *rsdt_copy = 0;
void *xsdt_copy = 0;

volatile uint32_t *gpe_trigger_count = NULL;
uint32_t max_gpe_number = 0;


/********************************************************
 * Function prototypes
 ********************************************************/

void find_batteries(void);
ACPI_HANDLE find_ec(UINT32 *gpe_number);
void find_ac_adapter(void);
void find_power_button(void);

void acpi_copy_string(char *dest, ACPI_OBJECT *pkg, int pkgoff, size_t maxsz, char *fallback);
void get_battery_status(struct one_battery_info_t *batinfo);
void get_battery_info(struct one_battery_info_t *batinfo);
void print_battery_info(struct one_battery_info_t *batinfo);
void acadapter_read_status(ACPI_HANDLE handle);
void enable_device_gpe(ACPI_HANDLE handle);

ACPI_STATUS ec_identify(ACPI_HANDLE obj, UINT32 nesting, void *context, void **res);
ACPI_STATUS acadapter_identify(ACPI_HANDLE obj, UINT32 nesting, void *context, void **res);
ACPI_STATUS battery_identify(ACPI_HANDLE obj, UINT32 nesting, void *context, void **res);
ACPI_STATUS power_button_identify(ACPI_HANDLE obj, UINT32 nesting, void *context, void **res);

void battery_notify_handler(ACPI_HANDLE handle, UINT32 value, void *context);
void acadapter_notify_handler(ACPI_HANDLE handle, UINT32 value, void *context);
UINT32 ec_gpe_handler(ACPI_HANDLE GpeDevice, UINT32 GpeNumber, void *Context);
void control_power_button_notify(ACPI_HANDLE handle, UINT32 value, void *context);
UINT32 fixed_power_button_handler(void *context);

ACPI_STATUS acpi_ex_handler(uint32_t function, 
                            ACPI_PHYSICAL_ADDRESS address, 
                            uint32_t bits, uint64_t *value, 
                            void *handler_context, void *region_context);
ACPI_STATUS ec_space_handler(UINT32 function, ACPI_PHYSICAL_ADDRESS address, 
                             UINT32 bits, UINT64 *value, 
                             void *handler_context, void *region_context);


/********************************************************
 * Callback functions for device discovery
 ********************************************************/

ACPI_STATUS battery_identify(ACPI_HANDLE obj, UINT32 nesting, void *context, void **res)
{
	//printk("ACPI: found a battery device\n");
	//printk("      0x%lx, 0x%x, 0x%lx, 0x%lx\n", obj, nesting, context, res);

    struct battery_info_t *info = (struct battery_info_t *)context;

    if(info->count < MAX_BATTERIES)
    {
        info->bat[info->count].handle = obj;
        info->count++;
    }

	return AE_OK;
}


ACPI_STATUS ec_identify(ACPI_HANDLE obj, UINT32 nesting, void *context, void **res)
{
    *(ACPI_HANDLE *)context = obj;
    // usually only one primary EC exists
    return AE_CTRL_TERMINATE;
}


ACPI_STATUS acadapter_identify(ACPI_HANDLE obj, UINT32 nesting, void *context, void **res)
{
    *(ACPI_HANDLE *)context = obj;
    // usually only one composite AC adapter
    return AE_CTRL_TERMINATE;
}


ACPI_STATUS power_button_identify(ACPI_HANDLE obj, UINT32 nesting, void *context, void **res)
{
    (void)nesting;
    (void)context;
    (void)res;

    ACPI_STATUS rv = AcpiInstallNotifyHandler(obj, ACPI_DEVICE_NOTIFY,
                                              control_power_button_notify, NULL);

    if(ACPI_SUCCESS(rv))
    {
        printk("ACPI: installed Control Method Power Button handler\n");
        enable_device_gpe(obj);
    }
    else
    {
        printk("ACPI: failed to install power button notify handler (err %i)\n", rv);
    }

    return AE_OK;
}


/********************************************************
 * Helper functions
 ********************************************************/

void get_battery_status(struct one_battery_info_t *batinfo)
{
    ACPI_STATUS status;
    ACPI_BUFFER buffer;
    ACPI_OBJECT *pkg;

    // initialize buffer for the result
    buffer.Length = ACPI_ALLOCATE_BUFFER;
    buffer.Pointer = NULL;

    // we got the battery handle from AcpiGetDevices()
    // read the _BST (Battery Status) package
    status = AcpiEvaluateObject(batinfo->handle, "_BST", NULL, &buffer);

    if(ACPI_SUCCESS(status))
    {
        pkg = (ACPI_OBJECT *)buffer.Pointer;

        // verify the return is a package with 4 elements
        if(pkg->Type == ACPI_TYPE_PACKAGE && pkg->Package.Count >= 4)
        {
            batinfo->state    = pkg->Package.Elements[0].Integer.Value;
            batinfo->rate     = pkg->Package.Elements[1].Integer.Value;
            batinfo->capacity = pkg->Package.Elements[2].Integer.Value;
            batinfo->voltage  = pkg->Package.Elements[3].Integer.Value;
        }

        // free the buffer allocated by ACPICA
        AcpiOsFree(buffer.Pointer);
    }
}


void print_battery_info(struct one_battery_info_t *batinfo)
{
    printk("ACPI: Battery #%d info:\n", batinfo - &sys_batinfo.bat[0]);
    printk("      st %llu, rate %llu, volt %llu, cap %llu\n", 
                batinfo->state, batinfo->rate,
                batinfo->voltage, batinfo->capacity);
    printk("      fullcap %llu, descap %llu, tech '%s'\n", 
                batinfo->full_capacity, 
                batinfo->design_capacity,
                batinfo->technology);
    printk("      model '%s'\n", batinfo->model);
    printk("      serial '%s'\n", batinfo->serial);
    printk("      manufacturer '%s'\n", batinfo->oem_info);
}


void acpi_copy_string(char *dest, ACPI_OBJECT *pkg, int pkgoff, size_t maxsz, char *fallback)
{
    char *s = pkg->Package.Elements[pkgoff].String.Pointer;
    size_t sz;

    if(s)
    {
        sz = strlen(s);

        if(sz >= maxsz)
        {
            memcpy(dest, s, maxsz - 1);
            dest[maxsz - 1] = '\0';
        }
        else if(sz == 0)
        {
            strcpy(dest, fallback);
        }
        else
        {
            strcpy(dest, s);
        }
    }
    else
    {
        strcpy(dest, fallback);
    }
}


void get_battery_info(struct one_battery_info_t *batinfo)
{
    ACPI_STATUS status;
    ACPI_BUFFER buffer;
    ACPI_OBJECT *pkg;

    // initialize buffer for the result
    buffer.Length = ACPI_ALLOCATE_BUFFER;
    buffer.Pointer = NULL;

    // read the _BIF (Battery Information) or the _BIX (Batter Extended
    // Information)package
    int is_bix = 1;
    int cap_off = 2;
    int model_off = 16;

    status = AcpiEvaluateObject(batinfo->handle, "_BIX", NULL, &buffer);

    if(ACPI_FAILURE(status))
    {
        // initialize buffer for the result
        buffer.Length = ACPI_ALLOCATE_BUFFER;
        buffer.Pointer = NULL;

        status = AcpiEvaluateObject(batinfo->handle, "_BIF", NULL, &buffer);
        is_bix = 0;
        cap_off = 1;
        model_off = 9;
    }

    if(ACPI_SUCCESS(status))
    {
        pkg = (ACPI_OBJECT *)buffer.Pointer;

        /*
        printk("pkg %lx, is_bix %d\n", pkg, is_bix);
        for(int z = 0; z < 10; z++) printk("%x ", pkg->Package.Elements[z].Integer.Value);
        printk("\n");
        */

        batinfo->power_unit = (pkg->Package.Elements[cap_off - 1].Integer.Value & 0xff);
        batinfo->design_capacity = pkg->Package.Elements[cap_off].Integer.Value;
        batinfo->full_capacity = pkg->Package.Elements[cap_off + 1].Integer.Value;
        batinfo->is_rechargeable = !!(pkg->Package.Elements[cap_off + 2].Integer.Value & 0xff);
        batinfo->design_voltage = pkg->Package.Elements[cap_off + 3].Integer.Value;
        batinfo->design_capacity_warn = pkg->Package.Elements[cap_off + 4].Integer.Value;
        batinfo->design_capacity_low = pkg->Package.Elements[cap_off + 5].Integer.Value;

        if(is_bix)
        {
            batinfo->capacity_gran[0] = pkg->Package.Elements[14].Integer.Value;
            batinfo->capacity_gran[1] = pkg->Package.Elements[15].Integer.Value;
            batinfo->cycle_count = pkg->Package.Elements[8].Integer.Value;
        }
        else
        {
            batinfo->capacity_gran[0] = pkg->Package.Elements[7].Integer.Value;
            batinfo->capacity_gran[1] = pkg->Package.Elements[8].Integer.Value;
            batinfo->cycle_count = 0;
        }

        if(pkg->Package.Elements[model_off].Type == ACPI_TYPE_STRING)
        {
            acpi_copy_string(batinfo->model, pkg, model_off, 64, "Generic model");
            acpi_copy_string(batinfo->serial, pkg, model_off + 1, 64, "Not provided");
            acpi_copy_string(batinfo->technology, pkg, model_off + 2, 8, "Unknown");
            acpi_copy_string(batinfo->oem_info, pkg, model_off + 3, 64, "Not provided");
        }

        // free the buffer allocated by ACPICA
        AcpiOsFree(buffer.Pointer);
    }
    else
    {
        printk("ACPI: could not read _BIF or _BIX (err %d)\n", status);
    }
}


void acadapter_read_status(ACPI_HANDLE handle)
{
    ACPI_STATUS	rv;
    ACPI_BUFFER buffer;
    ACPI_OBJECT *obj;
    UINT64 sta = 0;

    // initialize buffer for the result
    buffer.Length = ACPI_ALLOCATE_BUFFER;
    buffer.Pointer = NULL;

    // check the batter is physically present
    rv = AcpiEvaluateObject(handle, "_PSR", NULL, &buffer);

    if(ACPI_SUCCESS(rv))
    {
        obj = (ACPI_OBJECT *)buffer.Pointer;

        if(obj->Type == ACPI_TYPE_INTEGER)
        {
            sta = obj->Integer.Value;
        }

        AcpiOsFree(buffer.Pointer);
    }
	else
	{
		printk("ACPI: failed to get AC adapter info: error %i\n", rv);
	}

    if(sta == 1)
    {
        printk("ACPI: power Status: AC Online\n");
    }
    else
    {
        printk("ACPI: power Status: Battery/Offline\n");
    }
}


#define EC_SC_PORT   0x66
#define EC_DATA_PORT 0x62

#define EC_FLAG_OBF  0x01 // Output Buffer Full (ready for host to read)
#define EC_FLAG_IBF  0x02 // Input Buffer Full (EC busy, host must wait)

#define EC_CMD_QUERY   0x84
#define EC_SC_SCI_EVT  0x20 


static int wait_for_ec_status(uint16_t port, uint8_t mask, uint8_t expected)
{
    volatile unsigned int i;

    for(i = 0; i < 1000000; i++)
    {
        if((inb(port) & mask) == expected)
        {
            return 0;
        }

        __asm__ __volatile__("pause":::"memory");
    }

    return -1;
}


void enable_device_gpe(ACPI_HANDLE handle)
{
    ACPI_STATUS	status;
    ACPI_BUFFER buffer;

    // initialize buffer for the result
    buffer.Length = ACPI_ALLOCATE_BUFFER;
    buffer.Pointer = NULL;

    status = AcpiEvaluateObject(handle, "_PRW", NULL, &buffer);

    if(ACPI_SUCCESS(status))
    {
        ACPI_OBJECT *package = (ACPI_OBJECT *)buffer.Pointer;
        UINT32 gpe_number = 0;
        ACPI_HANDLE gpe_device = NULL;

        // Check if index 0 is a simple integer or a nested package
        if(package->Package.Elements[0].Type == ACPI_TYPE_INTEGER)
        {
            gpe_number = (UINT32)package->Package.Elements[0].Integer.Value;
        }
        else if(package->Package.Elements[0].Type == ACPI_TYPE_PACKAGE)
        {
            // Nested package: [GpeDevice, GpeNumber]
            gpe_device = package->Package.Elements[0].Package.Elements[0].Reference.Handle;
            gpe_number = (UINT32)package->Package.Elements[0].Package.Elements[1].Integer.Value;
        }

        printk("ACPI: enabling GPE %d for device %lx\n", gpe_number, gpe_device);

        // Now manually enable the GPE for runtime events
        AcpiEnableGpe(gpe_device, gpe_number);

        AcpiOsFree(buffer.Pointer);
    }
	else
	{
		printk("ACPI: failed to read _PRW package: error %i\n", status);
	}
}


/********************************************************
 * Event and notification handlers for different devices,
 * installed at boot when devices are found and
 * configured.
 ********************************************************/

UINT32 ec_gpe_handler(ACPI_HANDLE GpeDevice, UINT32 GpeNumber, void *Context)
{
    ACPI_HANDLE ec_handle = (ACPI_HANDLE)Context;
    uint8_t st = inb(EC_SC_PORT);

    //printk("ec_gpe_handler: st %x\n", st);

    if(GpeNumber < max_gpe_number)
    {
        gpe_trigger_count[GpeNumber]++;
    }

    if(st & EC_SC_SCI_EVT)
    {
        // 1. Send Query Command (0x84)
        outb(EC_SC_PORT, EC_CMD_QUERY);

        // 2. Wait for OBF to be full (Data ready to read)
        if(wait_for_ec_status(EC_SC_PORT, EC_FLAG_OBF, EC_FLAG_OBF) != 0)
        {
            kpanic("ec_gpe_handler: OBF timeout\n");
            return AE_TIME;
        }

        uint8_t val = inb(EC_DATA_PORT);

        if(val)
        {
            char methodname[8];

            ksprintf(methodname, 8, "_Q%02X", val);

            // 3. Execute the corresponding AML method (e.g., \_SB.PCI0.LPCB.EC._Q0A)
            AcpiEvaluateObject(ec_handle, methodname, NULL, NULL);
        }
    }

    return ACPI_INTERRUPT_HANDLED | ACPI_REENABLE_GPE;
}


void battery_notify_handler(ACPI_HANDLE handle, UINT32 value, void *context)
{
    (void)handle;

    struct one_battery_info_t *batinfo = (struct one_battery_info_t *)context;

    if(value == 0x80)
    {
        printk("ACPI: battery info changed\n");

        // Battery status changed. Re-evaluate _BST
	    get_battery_status(batinfo);
	    print_battery_info(batinfo);
    }
}


void acadapter_notify_handler(ACPI_HANDLE handle, UINT32 value, void *context)
{
    ACPI_HANDLE acad_handle = (ACPI_HANDLE)context;

    (void)handle;

    if(value == 0x80)
    {
        printk("ACPI: AC adapter info changed\n");
        acadapter_read_status(acad_handle);
    }

    //printk("acadapter_notify_handler: value 0x%x, handle 0x%lx\n", value, handle);
}


ACPI_STATUS ec_space_handler(UINT32 function, ACPI_PHYSICAL_ADDRESS address, 
                             UINT32 bits, UINT64 *value, 
                             void *handler_context, void *region_context)
{
    //printk("ec_space_handler: bits 0x%x, func 0x%x, addr 0x%x\n", bits, function, address);

    // EC operations are byte-aligned
    if(bits != 8)
    {
        return AE_BAD_PARAMETER;
    }

    if(function == ACPI_READ)
    {
        // 1. Wait for IBF to be empty (Ready to send command)
        if(wait_for_ec_status(EC_SC_PORT, EC_FLAG_IBF, 0) != 0)
        {
            return AE_TIME;
        }

        outb(EC_SC_PORT, 0x80); // RD_EC

        // 2. Wait for IBF to be empty (Ready to send address)
        if(wait_for_ec_status(EC_SC_PORT, EC_FLAG_IBF, 0) != 0)
        {
            return AE_TIME;
        }

        outb(EC_DATA_PORT, (UINT8)address);

        // 3. Wait for OBF to be full (Data ready to read)
        if(wait_for_ec_status(EC_SC_PORT, EC_FLAG_OBF, EC_FLAG_OBF) != 0)
        {
            return AE_TIME;
        }

        *value = (UINT64)inb(EC_DATA_PORT);
    } 
    else if(function == ACPI_WRITE)
    {
        if(wait_for_ec_status(EC_SC_PORT, EC_FLAG_IBF, 0) != 0)
        {
            return AE_TIME;
        }

        outb(EC_SC_PORT, 0x81); // WR_EC

        if(wait_for_ec_status(EC_SC_PORT, EC_FLAG_IBF, 0) != 0)
        {
            return AE_TIME;
        }

        outb(EC_DATA_PORT, (UINT8)address);

        if(wait_for_ec_status(EC_SC_PORT, EC_FLAG_IBF, 0) != 0)
        {
            return AE_TIME;
        }

        outb(EC_DATA_PORT, (UINT8)*value);
    }

    return AE_OK;
}


ACPI_STATUS acpi_ex_handler(uint32_t function, 
                            ACPI_PHYSICAL_ADDRESS address, 
                            uint32_t bits, uint64_t *value, 
                            void *handler_context, void *region_context)
{
    (void)function;
    (void)address;
    (void)bits;
    (void)value;
    (void)handler_context;
    (void)region_context;

	kpanic("**** acpi_ex_handler:\n");

    return AE_OK;
}


#define BRK                     (KEYCODE_BREAK_MASK << 8)

/*
 * Handler for Fixed Hardware Power Button (PM1a_STS bit 8)
 */
UINT32 fixed_power_button_handler(void *context)
{
    (void)context;

    //printk("ACPI: Fixed Power Button pressed!\n");

    kbdbuf_enqueue(&kbd_queue, KEYCODE_POWER);
    kbdbuf_enqueue(&kbd_queue, KEYCODE_POWER | BRK);
    unblock_kernel_task(kbd_task);

    return ACPI_INTERRUPT_HANDLED;
}


/*
 * Handler for Control Method Power Button (PNP0C0C)
 */
void control_power_button_notify(ACPI_HANDLE handle, UINT32 value, void *context)
{
    (void)handle;
    (void)context;

    // 0x80 = S0 Power Button Pressed (ACPI Spec Section 4.8.3.1.2)
    if(value == 0x80)
    {
        //printk("ACPI: Control Method Power Button pressed!\n");

        kbdbuf_enqueue(&kbd_queue, KEYCODE_POWER);
        kbdbuf_enqueue(&kbd_queue, KEYCODE_POWER | BRK);
        unblock_kernel_task(kbd_task);
    }
}

#undef BRK


/********************************************************
 * Functions to find specific devices, e.g. batteries
 * Each function finds the device, evaluates its object
 * and installs a notify handler.
 ********************************************************/

void find_batteries(void)
{
    ACPI_STATUS	rv;
    int i;

	rv = AcpiGetDevices("PNP0C0A", battery_identify, &sys_batinfo, NULL);

	if(ACPI_FAILURE(rv))
	{
		printk("ACPI: failed to get battery info: error %i\n", rv);
	}
	else
	{
        for(i = 0; i < sys_batinfo.count; i++)
        {
            ACPI_BUFFER buffer;
            ACPI_OBJECT *obj;
            UINT64 sta = 0;

            // initialize buffer for the result
            buffer.Length = ACPI_ALLOCATE_BUFFER;
            buffer.Pointer = NULL;

            // check the batter is physically present
            rv = AcpiEvaluateObject(sys_batinfo.bat[i].handle, "_STA", NULL, &buffer);

            if(ACPI_SUCCESS(rv))
            {
                obj = (ACPI_OBJECT *)buffer.Pointer;

                if(obj->Type == ACPI_TYPE_INTEGER)
                {
                    sta = obj->Integer.Value;
                }

                AcpiOsFree(buffer.Pointer);

        	    if(sta & 0x10)
        	    {
            	    get_battery_status(&sys_batinfo.bat[i]);
            	    get_battery_info(&sys_batinfo.bat[i]);
        	        sys_batinfo.bat[i].is_present = 1;
        	    }
        	    else
        	    {
        	        sys_batinfo.bat[i].is_present = 0;
        	    }

                // Register our battery handler
                rv = AcpiInstallNotifyHandler(sys_batinfo.bat[i].handle,
                                              ACPI_DEVICE_NOTIFY,
                                              battery_notify_handler,
                                              &sys_batinfo.bat[i]);

                enable_device_gpe(sys_batinfo.bat[i].handle);
            }
	    }

    	printk("ACPI: found %d battery device(s)\n", sys_batinfo.count);

        for(i = 0; i < sys_batinfo.count; i++)
        {
    	    print_battery_info(&sys_batinfo.bat[i]);
        }
	}
}


ACPI_HANDLE find_ec(UINT32 *gpe_number)
{
    //UINT64 value;
    ACPI_STATUS	rv;
    ACPI_HANDLE ec_handle = NULL;
    ACPI_TABLE_ECDT *ecdt;

    *gpe_number = 0;

    rv = AcpiGetTable(ACPI_SIG_ECDT, 1, (ACPI_TABLE_HEADER **)&ecdt);

    if(ACPI_SUCCESS(rv))
    {
        printk("ACPI: looking for EC in ECDT table\n");
        *gpe_number = ecdt->Gpe;

        rv = AcpiGetHandle(NULL, (ACPI_STRING)ecdt->Id, &ec_handle);
    }

    if(ec_handle == NULL)
    {
        printk("ACPI: looking for EC in namespace\n");
    	rv = AcpiGetDevices("PNP0C09", ec_identify, &ec_handle, NULL);

        //printk("ACPI: EC rv %x, ec_handle %lx\n", rv, ec_handle);

        if(ACPI_SUCCESS(rv))
    	{
            ACPI_BUFFER buffer;
            ACPI_OBJECT *obj;

            // initialize buffer for the result
            buffer.Length = ACPI_ALLOCATE_BUFFER;
            buffer.Pointer = NULL;

            rv = AcpiEvaluateObject(ec_handle, "_GPE", NULL, &buffer);

            if(ACPI_SUCCESS(rv))
            {
                obj = (ACPI_OBJECT *)buffer.Pointer;

                if(obj->Type == ACPI_TYPE_INTEGER)
                {
                    *gpe_number = obj->Integer.Value;
                }

                AcpiOsFree(buffer.Pointer);
            }
        }
	}

	if(ACPI_FAILURE(rv))
	{
		printk("ACPI: failed to get Embedded Controller (EC) info: error %i\n", rv);
	}

    if(gpe_number)
	{
        printk("ACPI: embedded controller GPE %d\n", *gpe_number);
	}

    if(ec_handle)
    {
        printk("ACPI: embedded controller EC handle %lx\n", ec_handle);

	    // Attach the handler to the EC device handle
        rv = AcpiInstallAddressSpaceHandler(ec_handle, ACPI_ADR_SPACE_EC, 
                                            ec_space_handler, NULL, NULL);

    	if(ACPI_FAILURE(rv))
    	{
    		printk("ACPI: AcpiInstallAddressSpaceHandler: error %i\n", rv);
    	}

        // Manual call to \_SB.EC._REG(3, 1)
        ACPI_OBJECT_LIST args;
        ACPI_OBJECT arg[2];

        arg[0].Type = ACPI_TYPE_INTEGER;
        arg[0].Integer.Value = ACPI_ADR_SPACE_EC;
        arg[1].Type = ACPI_TYPE_INTEGER;
        arg[1].Integer.Value = 1; // 1 = Connect

        args.Count = 2;
        args.Pointer = arg;

        AcpiEvaluateObject(ec_handle, "_REG", &args, NULL);
    }

    while(inb(EC_SC_PORT) & EC_SC_SCI_EVT)
    {
        if(wait_for_ec_status(EC_SC_PORT, EC_FLAG_IBF, 0) != 0)
        {
            break;
        }

        outb(EC_SC_PORT, EC_CMD_QUERY);

        if(wait_for_ec_status(EC_SC_PORT, EC_FLAG_OBF, EC_FLAG_OBF) != 0)
        {
            break;
        }

        (void)inb(EC_DATA_PORT); // discard stale warm-boot event
    }

    return ec_handle;
}


void find_ac_adapter(void)
{
    ACPI_STATUS	rv;
    ACPI_HANDLE acad_handle = NULL;

	rv = AcpiGetDevices("ACPI0003", acadapter_identify, &acad_handle, NULL);

    //printk("ACPI: EC rv %x, acad_handle %lx\n", rv, acad_handle);

	if(ACPI_FAILURE(rv))
	{
		printk("ACPI: failed to get AC adapter info: error %i\n", rv);
	}
	else
	{
	    acadapter_read_status(acad_handle);

	    // Attach the handler to the EC device handle
        AcpiInstallNotifyHandler(acad_handle, ACPI_ALL_NOTIFY, 
                                 acadapter_notify_handler, acad_handle);

        enable_device_gpe(acad_handle);
	}
}


void find_power_button(void)
{
    ACPI_STATUS rv;

    // Install and enable Fixed Hardware Power Button event.
    // On laptops that only use PNP0C0C, FADT_FIXED_PWR_BUTTON may be set,
    // in which case this won't fire and is harmless anyway.
    rv = AcpiInstallFixedEventHandler(ACPI_EVENT_POWER_BUTTON,
                                      fixed_power_button_handler, NULL);

    if(ACPI_SUCCESS(rv))
    {
        rv = AcpiEnableEvent(ACPI_EVENT_POWER_BUTTON, 0);

        if(ACPI_SUCCESS(rv))
        {
            printk("ACPI: enabled Fixed Power Button\n");
        }
        else
        {
            printk("ACPI: failed to enable Fixed Power Button: %i\n", rv);
        }
    }

    // Discover and attach to any Control Method Power Button (PNP0C0C)
    rv = AcpiGetDevices("PNP0C0C", power_button_identify, NULL, NULL);

    if(ACPI_FAILURE(rv))
    {
        printk("ACPI: failed to enable Control Method Power Button (err %i)\n", rv);
    }
}


/********************************************************
 * Main module functions
 ********************************************************/

int init_module(void)
{
    ACPI_STATUS	rv;
    ACPI_TABLE_HEADER *FADT_Header;
    ACPI_HANDLE ec_handle = NULL;
    UINT32 ec_gpe_number = 0;
    physical_addr phys;
    virtual_addr virt;
    size_t sz;

    printk("Loading ACPICA..\n");

	rv = AcpiInitializeSubsystem();

	if(ACPI_FAILURE(rv))
	{
		printk("ACPI: AcpiInitializeSubsystem: error %i\n", rv);
		return rv;
	}

	rv = AcpiInitializeTables(NULL, 16, FALSE);

	if(ACPI_FAILURE(rv))
	{
		printk("ACPI: AcpiInitializeTables: error %i\n", rv);
		AcpiTerminate();
		return rv;
	}

	rv = AcpiLoadTables();

	if(ACPI_FAILURE(rv))
	{
		printk("ACPI: AcpiLoadTables: error %i\n", rv);
		AcpiTerminate();
		return rv;
	}

    // This fix for real hardware is taken from the following post:
    //    https://forum.osdev.org/viewtopic.php?t=33640
    /*
    rv = AcpiInstallAddressSpaceHandler(ACPI_ROOT_OBJECT, ACPI_ADR_SPACE_EC,
                                        acpi_ex_handler, NULL, NULL);

	if(ACPI_FAILURE(rv))
	{
		printk("ACPI: AcpiInstallAddressSpaceHandler: 3 error %i\n", rv);
	}
	*/

    // get Embedded Controller (EC) info
    ec_handle = find_ec(&ec_gpe_number);

	rv = AcpiEnableSubsystem(ACPI_FULL_INITIALIZATION);

	if(ACPI_FAILURE(rv))
	{
		printk("ACPI: AcpiEnableSubsystem: error %i\n", rv);
		AcpiTerminate();
		return rv;
	}

    // now init ACPI objects
	rv = AcpiInitializeObjects(ACPI_FULL_INITIALIZATION);

	if(ACPI_FAILURE(rv))
	{
		printk("ACPI: AcpiInitializeObjects: error %i\n", rv);
		AcpiTerminate();
		return rv;
	}

    // get battery info (for real hardware)
    find_batteries();

    // get AC adapter info (for real hardware)
    find_ac_adapter();

    // get power button info (for VMs and real hardware)
    find_power_button();

    AcpiUpdateAllGpes();

    /*
    ACPI_EVENT_STATUS event_status;

    // loop through a range of GPEs to check their status
    for(uint32_t i = 0; i < 32; i++)
    {
        rv = AcpiGetGpeStatus(NULL, i, &event_status);
    
        if(ACPI_SUCCESS(rv))
        {
            printk("GPE %02X: ", i);
            if(event_status & ACPI_EVENT_FLAG_ENABLE_SET) printk("[ENABLED] ");
            if(event_status & ACPI_EVENT_FLAG_STATUS_SET) printk("[ACTIVE/FIRED] ");
            if(event_status & ACPI_EVENT_FLAG_MASKED)     printk("[MASKED] ");
            if(event_status == 0)                         printk("[OFF]");
            printk("\n");
        }
    }
    */

    // clear any "zombie" GPEs
    for(uint32_t i = 0; i < 32; i++)
    {
        if(ACPI_FAILURE(AcpiClearGpe(NULL, i)))
        {
            printk("ACPI: failed to clear GPE %d\n", i);
        }
    }

    // install GPE handler for the embedded controller (EC)
    if(ec_gpe_number)
    {
        rv = AcpiInstallGpeHandler(NULL, ec_gpe_number, 
                                   ACPI_GPE_LEVEL_TRIGGERED, ec_gpe_handler, (void *)ec_handle);

        if(ACPI_SUCCESS(rv))
        {
            rv = AcpiEnableGpe(NULL, ec_gpe_number);
    
            if(ACPI_FAILURE(rv))
            {
                printk("ACPI: failed to enable EC GPE (GPE %d, error %i)\n", ec_gpe_number, rv);
            }
        }
        else
        {
            printk("ACPI: failed to install EC GPE handler (GPE %d, error %i)\n", ec_gpe_number, rv);
        }
    }

    // get the reset register from the FADT table
	ResetReg.Address = 0;
	rv = AcpiGetTable("FACP", 1, &FADT_Header);

	if(ACPI_FAILURE(rv))
	{
		printk("ACPI: failed to get FADT: error %i\n", rv);
	}
	else
	{
	    struct FADT *FADT_Table = (struct FADT *)FADT_Header;
	    char *sig = FADT_Table->h.Signature;

	    if(sig[0] == 'F' &&
	       sig[1] == 'A' &&
	       sig[2] == 'C' &&
	       sig[3] == 'P')
	    {
	        printk("ACPI: SCI_Interrupt 0x%x, SMI_CommandPort 0x%x\n", 
	               FADT_Table->SCI_Interrupt, FADT_Table->SMI_CommandPort);

            uint16_t word = inw(FADT_Table->PM1aControlBlock);

            if(!(word & 0x01))  // check the SCI_EN bit
            {
                printk("ACPI: system still in Legacy Mode\n");
            }
            else
            {
                printk("ACPI: system in ACPI Mode\n");
            }

            word = inw(FADT_Table->PM1aEventBlock);
	        printk("ACPI: PM1a_STS (0x%x): 0x%x\n", FADT_Table->PM1aEventBlock, word);
	        // clear stale warm boot status bits
	        //outw(FADT_Table->PM1aEventBlock, 0xFFFF);

            word = inw(FADT_Table->PM1aEventBlock + (FADT_Table->PM1EventLength / 2));
	        printk("ACPI: PM1a_EN (0x%x): 0x%x\n", 
	                FADT_Table->PM1aEventBlock + (FADT_Table->PM1EventLength / 2), word);

            // enable power button events
            //outw(FADT_Table->PM1aEventBlock + (FADT_Table->PM1EventLength / 2), word | (1 << 8));

            printk("ACPI: GPE0Length %u, GPE1Length %u, GPE1Base %u\n", 
                    FADT_Table->GPE0Length, FADT_Table->GPE1Length, FADT_Table->GPE1Base);

            // save these into global variables
            gpe0_count = (FADT_Table->GPE0Length / 2) * 8;
            gpe1_count = (FADT_Table->GPE1Length / 2) * 8;
            gpe1_base = FADT_Table->GPE1Base;

            // alloc an array to keep track of GPE invocations
            if(gpe1_count && gpe1_base)
            {
                max_gpe_number = gpe1_base + gpe1_count;
            }
            else
            {
                max_gpe_number = gpe0_count;
            }

            if((gpe_trigger_count = kmalloc(max_gpe_number * sizeof(uint32_t))))
            {
                A_memset((void *)gpe_trigger_count, 0, max_gpe_number * sizeof(uint32_t));
            }

	        printk("ACPI: checking the Reset Register:\n");

            // Validate values according to the ACPI specification:
            //    https://uefi.org/htmlspecs/ACPI_Spec_6_4_html/04_ACPI_Hardware_Specification/ACPI_Hardware_Specification.html#reset-register

#define PRINTERR(str, val)  \
    printk("ACPI: %s (0x%x)\n", str, FADT_Table->ResetReg. val);

            if(FADT_Table->ResetReg.AddressSpace != ACPI_ADDRESS_SPACE_SYSTEM_MEMORY &&
               FADT_Table->ResetReg.AddressSpace != ACPI_ADDRESS_SPACE_SYSTEM_IO &&
               FADT_Table->ResetReg.AddressSpace != ACPI_ADDRESS_SPACE_SYSTEM_PCI_CONFIG)
            {
    	        PRINTERR("invalid address space", AddressSpace);
            }
            else if(FADT_Table->ResetReg.BitWidth != 8)
            {
    	        PRINTERR("invalid bit width", BitWidth);
            }
            else if(FADT_Table->ResetReg.BitOffset != 0)
            {
    	        PRINTERR("invalid bit offset", BitOffset);
            }
            else
            {
                printk("ACPI: address " _XPTR_ ", value 0x%x\n",
                        FADT_Table->ResetReg.Address,
                        FADT_Table->ResetValue);
                ResetReg.AddressSpace = FADT_Table->ResetReg.AddressSpace;
                ResetReg.BitWidth = FADT_Table->ResetReg.BitWidth;
                ResetReg.BitOffset = FADT_Table->ResetReg.BitOffset;
                ResetReg.AccessSize = FADT_Table->ResetReg.AccessSize;
                ResetReg.Address = FADT_Table->ResetReg.Address;
                ResetValue = FADT_Table->ResetValue;

                // If the address is in system memory space, map the physical
                // address to a virtual address for later use
                if(ResetReg.AddressSpace == ACPI_ADDRESS_SPACE_SYSTEM_MEMORY)
                {
                    // This will unfortunately map the whole page
                    ResetReg.Address = mmio_map(ResetReg.Address, ResetReg.Address + 1);
                }
            }

#undef PRINTERR

	    }
	    else
	    {
	        printk("ACPI: skipping FADT with invalid signature\n");
	    }
	}

    // Keep cache copies of some of the tables that might be used later
    if((phys = AcpiOsGetRootPointer()))
    {
        // map RSDP to a virtual address
        virt = PHYS_TO_HIMEM(phys);
        sz = (((struct RSDPDescriptor *)virt)->Revision == 2) ?
                    ((struct RSDPDescriptor20 *)virt)->Length :
                    sizeof(struct RSDPDescriptor);

        if((rsdp_copy = kmalloc(sz)))
        {
            A_memcpy(rsdp_copy, (void *)virt, sz);
        }

        // if this is ACPI 2.0 and we have an XSDT, grab it
        if(((struct RSDPDescriptor20 *)rsdp_copy)->firstPart.Revision == 2 &&
           ((struct RSDPDescriptor20 *)rsdp_copy)->XsdtAddress != 0)
        {
            phys = ((struct RSDPDescriptor20 *)rsdp_copy)->XsdtAddress;
            virt = PHYS_TO_HIMEM(phys);
            sz = ((struct XSDT *)virt)->h.Length;

            if((xsdt_copy = kmalloc(sz)))
            {
                A_memcpy(xsdt_copy, (void *)virt, sz);
            }
        }

        // if this is ACPI 2.0 and we don't have an XSDT, or if this
        // is ACPI 1.0, grab the RSDT
        if(((struct RSDPDescriptor *)rsdp_copy)->RsdtAddress != 0)
        {
            phys = ((struct RSDPDescriptor *)rsdp_copy)->RsdtAddress;
            virt = PHYS_TO_HIMEM(phys);
            sz = ((struct RSDT *)virt)->h.Length;

            if((rsdt_copy = kmalloc(sz)))
            {
                A_memcpy(rsdt_copy, (void *)virt, sz);
            }
        }
    }

    printk("Finished loading ACPICA..\n");

    return 0;
}


void acpi_get_gpe(char *buf, size_t bufsz, int gpe);

void acpi_get_gpe(char *buf, size_t bufsz, int gpe)
{
    ACPI_EVENT_STATUS event_status;
	ACPI_STATUS	rv;
    char *p = buf;

    *p = '\0';

    rv = AcpiGetGpeStatus(NULL, gpe, &event_status);

    if(ACPI_SUCCESS(rv))
    {
        if((uint32_t)gpe < max_gpe_number && gpe_trigger_count != NULL)
        {
            ksprintf(p, bufsz, "%6d", gpe_trigger_count[gpe]);
        }
        else
        {
            ksprintf(p, bufsz, "%6d", 0);
        }

        p += strlen(p);

        if(event_status == 0)
        {
            ksprintf(p, bufsz, "off\n");
        }
        else
        {
            ksprintf(p, bufsz, "  %s", 
                        (event_status & ACPI_EVENT_FLAG_ENABLE_SET) ? "enabled " : 
                                                                      "disabled");
            p += strlen(p);

            ksprintf(p, bufsz, "  %s", 
                        (event_status & ACPI_EVENT_FLAG_STATUS_SET) ? "set" : 
                                                                      "   ");
            p += strlen(p);

            ksprintf(p, bufsz, "  %s", 
                        (event_status & ACPI_EVENT_FLAG_MASKED) ? "masked\n" : 
                                                                  "unmasked\n");
        }
    }
}


void *acpi_get_table(char *signature)
{
	ACPI_STATUS	rv;
	ACPI_TABLE_HEADER *TableHeader;

    // these two tables are found via pointers in the RSDP, and we should
    // have cached copies of them
    if(memcmp(signature, "XSDT", 4) == 0)
    {
        return xsdt_copy;
    }

    if(memcmp(signature, "RSDT", 4) == 0)
    {
        return rsdt_copy;
    }

    // for other tables, ask ACPICA for a copy
	rv = AcpiGetTable(signature, 1, &TableHeader);

	if(ACPI_FAILURE(rv))
	{
	    printk("ACPI: could not find table '%s'\n", signature);
	    return NULL;
	}

    return TableHeader;
}


void acpi_parse_madt(void)
{
    physical_addr phys;
    virtual_addr virt;
    void *table;
    char *p, *p2;
    int i, entries, is_xsdt;

    if((table = acpi_get_table("XSDT")))
    {
        is_xsdt = 1;
        entries = (((struct XSDT *)table)->h.Length - 
                            sizeof(((struct XSDT *)table)->h)) / 8;
    }
    else if((table = acpi_get_table("RSDT")))
    {
        is_xsdt = 0;
        entries = (((struct RSDT *)table)->h.Length - 
                            sizeof(((struct RSDT *)table)->h)) / 4;
    }
    else
    {
        printk("ACPI: cannot find XSDT or RSDT..\n");
        processor_count = 1;
        return;
    }

    processor_count = 0;
    printk("ACPI: found %s with %d entries\n", is_xsdt ? "XSDT" : "RSDT", entries);

    /*
     * Iterate through table entries to find the MADT table, which has a
     * signature 'APIC'.
     *
     * See: https://wiki.osdev.org/MADT
     */
    for(i = 0; i < entries; i++)
    {
        phys = (physical_addr)(is_xsdt ? 
                            ((struct XSDT *)table)->PointerToOtherSDT[i] :
                            ((struct RSDT *)table)->PointerToOtherSDT[i]);

        virt = PHYS_TO_HIMEM(phys);

        p = (char *)virt;

        if(p[0] == 'A' && p[1] == 'P' && p[2] == 'I' && p[3] == 'C')
        {
            struct MADT *madt = (struct MADT *)virt;

            lapic_phys = madt->LocalAPICAddress;
            printk("ACPI: found MADT with length %d\n", madt->h.Length);

            for(p2 = (char *)madt->Entries; p2 < p + madt->h.Length; p2 += p2[1])
            {
                switch(p2[0])
                {
                    case MADT_ENTRY_PROC_LOCAL_APIC:
                    {
                        struct MADT_LAPIC *lapic = (struct MADT_LAPIC *)p2;

                        if(lapic->Flags & 0x1)
                        {
                            if(processor_count >= MAX_CORES)
                            {
                                printk("ACPI: too many cores (max %d)\n", MAX_CORES);
                                goto skip;
                            }

                            printk("ACPI: found core #%d (lapic id %d)\n", 
                                    processor_count, p2[3]);
                            processor_local_data[processor_count].cpuid = processor_count;
                            processor_local_data[processor_count].lapicid = lapic->APICID;
                            processor_count++;
                        }
                        break;
                    }

                    case MADT_ENTRY_IOAPIC:
                    {
                        struct MADT_IOAPIC *ioapic = (struct MADT_IOAPIC *)p2;

                        printk("ACPI: found I/O APIC id %d\n", ioapic->IOAPICID);
                        ioapic_add(ioapic->GlobalSysIntBase, ioapic->IOAPICAddress);
                        break;
                    }

                    case MADT_ENTRY_IOAPIC_INT_SRC_OVERRIDE:
                    {
                        struct MADT_IOPIC_ISO *ioapic = (struct MADT_IOPIC_ISO *)p2;

                        printk("ACPI: found Interrupt Source Override\n");
                        printk("ACPI:   bus %d, IRQ %d -> %d, flags 0x%x\n",
                                ioapic->BusSource, ioapic->IRQSource,
                                ioapic->GlobalSysInt, ioapic->Flags);

                        irq_redir[ioapic->IRQSource].gsi = ioapic->GlobalSysInt;
                        irq_redir[ioapic->IRQSource].flags = ioapic->Flags;
                        break;
                    }

                    default:
                        /*
                         * TODO: parse other entry types.
                         */
                        break;
                }
            }
        }
    }

skip:

    if(processor_count == 0)
    {
        processor_count = 1;
    }
}


void cleanup_module(void)
{
    printk("Unloading ACPICA..\n");
    AcpiOsTerminate();
}


void acpi_sleep(int state)
{
    if(AcpiEnterSleepStatePrep(state) == AE_OK)
    {
        AcpiEnterSleepState(state);
    }
}


/*
 * This function is not tested except for the system I/O reset code, which 
 * is tested on Oracle VM VirtualBox.
 */
void acpi_reset(void)
{
    if(ResetReg.Address == 0)
    {
        return;
    }

    switch(ResetReg.AddressSpace)
    {
        case ACPI_ADDRESS_SPACE_SYSTEM_MEMORY:
            mmio_outb(ResetReg.Address, ResetValue);
            break;

        case ACPI_ADDRESS_SPACE_SYSTEM_IO:
            outb(ResetReg.Address, ResetValue);
            break;

        case ACPI_ADDRESS_SPACE_SYSTEM_PCI_CONFIG:
        {
            struct pci_dev_t pci;

            pci.config_space = 0;
            pci.segment = 0;
            pci.bus = 0;
            pci.dev = (ResetReg.Address >> 32) & 0xff;
            pci.function = (ResetReg.Address >> 16) & 0xff;

            pci_config_write_byte(&pci, (ResetReg.Address & 0xff), ResetValue);
            /*
            pci_config_write_byte(0, (ResetReg.Address >> 32) & 0xff,
                                     (ResetReg.Address >> 16) & 0xff, 
                                     (ResetReg.Address & 0xff), ResetValue);
            */        
            break;
        }

        default:
            break;
    }
}


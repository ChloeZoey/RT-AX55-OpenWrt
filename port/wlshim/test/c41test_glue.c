// SPDX-License-Identifier: GPL-2.0-only
/* Carrier for the 4.1-ABI test driver object (see c41test.c). */
#include <linux/module.h>

int blob_c41test_init(void);
void blob_c41test_exit(void);

static int __init c41test_glue_init(void)
{
	return blob_c41test_init();
}

static void __exit c41test_glue_exit(void)
{
	blob_c41test_exit();
}

module_init(c41test_glue_init);
module_exit(c41test_glue_exit);
MODULE_DESCRIPTION("c41shim self-test: an Ethernet echo driver built with the 4.1 vendor ABI");
MODULE_LICENSE("GPL");

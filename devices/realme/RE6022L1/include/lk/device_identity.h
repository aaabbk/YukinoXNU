#pragma once
/* Board identity shown by the Miuix boot menu. It lives here rather than on the
 * compiler command line because the model name contains a space, and a -D with
 * a space would be split into two arguments before it ever reaches the file. */
#define LK_MIUIX_MODEL "Realme Neo7"

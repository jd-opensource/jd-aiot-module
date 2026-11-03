#ifndef JOYINSIDE_VERSION_H
#define JOYINSIDE_VERSION_H

/* Product firmware / hardware version strings. Single source of truth shared by
   xiot property reporting (svc_iot_cloud), AT READ_VERSION (svc_at_uart) and the
   host-side merge_all.sh (parses FIRM_VERSION to name the combined OTA image).
   Bump in lockstep with the US673 co-processor firmware — the two are a matched
   pair and must upgrade together. */

#undef FIRM_VERSION
#define FIRM_VERSION "2.1.13"

#define HW_OEM        "JD"
#define HW_VERSION    "V2"

#endif /* JOYINSIDE_VERSION_H */

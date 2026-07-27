/*
 * iot_version.h — product firmware/hardware version strings for xiot reporting.
 *
 * Ported from the reference (temp_code/main/version.h) so device-info property
 * notifications carry the shipped values. This is currently the only consumer;
 * TODO: if the AT READ_VERSION path and OTA reporting need to share one source
 * of truth, promote these to a project-wide version header.
 */

#pragma once

#define FIRM_VERSION  "2.0.3"
#define HW_OEM        "JD"
#define HW_VERSION    "V2"

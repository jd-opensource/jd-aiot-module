idf_component_register(SRCS "xmodem.c" "xmodem_transmitter.c"
                    INCLUDE_DIRS ".")

# Vendored third-party XMODEM transmitter carried in as-is. It predates this
# project's -Wall -Werror=all; suppress its warnings (-w) rather than patch
# vendor sources. Bare -Wno-error can't undo IDF's -Werror=all (needs per-warning
# -Wno-error=), so use -w for this component only.
target_compile_options(${COMPONENT_LIB} PRIVATE -w)

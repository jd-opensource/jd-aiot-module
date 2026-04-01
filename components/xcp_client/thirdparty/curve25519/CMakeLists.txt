cmake_minimum_required(VERSION 3.5)

project (curve25519)

set(SOURCES
    source/curve25519_dh.c
    source/curve25519_mehdi.c
    source/curve25519_order.c
    source/curve25519_utils.c
    source/custom_blind.c
    source/ed25519_sign.c
    source/ed25519_verify.c
    source/sha512.c
)

add_library(curve25519 STATIC ${SOURCES})

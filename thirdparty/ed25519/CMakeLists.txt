cmake_minimum_required(VERSION 3.5)

project (ed25519)

set(SOURCES
    src/add_scalar.c
    src/fe.c
    src/ge.c
    src/key_exchange.c
    src/keypair.c
    src/sc.c
    src/sha512.c
    src/sign.c
    src/verify.c
)

add_library(ed25519 STATIC ${SOURCES})


add_executable(ed25519_test test.c)

target_include_directories(ed25519
    PRIVATE 
        ${PROJECT_SOURCE_DIR}/src
)

target_include_directories(ed25519_test
    PRIVATE 
        ${PROJECT_SOURCE_DIR}/src
)

target_link_libraries(ed25519_test
    PRIVATE
        ed25519
)
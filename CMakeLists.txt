cmake_minimum_required(VERSION 3.14)
project(NeonSnakePSP C)

set(CMAKE_C_STANDARD 99)

add_executable(${PROJECT_NAME} main.c)

target_link_libraries(${PROJECT_NAME} PRIVATE
    pspgu
    pspgum
    pspdebug
    pspdisplay
    pspge
    pspctrl
    psprtc
    m
)

create_pbp_file(
    TARGET ${PROJECT_NAME}
    ICON_PATH NULL
    BACKGROUND_PATH NULL
    PREVIEW_PATH NULL
    TITLE "Neon Cyber-Snake"
    BUILD_PRX
    ENC_PRX
)

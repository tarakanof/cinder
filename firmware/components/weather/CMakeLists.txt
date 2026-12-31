idf_component_register(SRCS "weather_face.c" "wx_clock.c" "wx_legacy.c" "wx_temp.c" "wx_shift.c" "wx_paint.c" "wx_layers.c" "wx_job.c" "wx_rain.c" "wx_faces.c" "wx_cast.c" "wx_wind.c" "wx_days.c" "wx_sun.c" "wx_air.c" "wx_moment.c" "wx_moment_paint.c" "wx_moment_print.c" "wx_moment_poly.c" "wx_moment_room.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES json)

target_compile_options(${COMPONENT_LIB} PRIVATE -ffp-contract=off)

file(GLOB art_headers "${CMAKE_CURRENT_SOURCE_DIR}/include/*.h")
set(art "${CMAKE_CURRENT_BINARY_DIR}/wx_art.h")
add_custom_command(OUTPUT "${art}"
    COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/gen_art.sh" "${CMAKE_CURRENT_BINARY_DIR}"
    DEPENDS gen_art.sh gen_art.c wx_paint.c weather_face.c wx_temp.c wx_shift.c wx_rain.c
            wx_faces.c wx_cast.c wx_wind.c wx_days.c wx_sun.c wx_clock.c wx_air.c ${art_headers}
    VERBATIM)
target_sources(${COMPONENT_LIB} PRIVATE "${art}")
target_include_directories(${COMPONENT_LIB} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_compile_definitions(${COMPONENT_LIB} PRIVATE WX_ART)

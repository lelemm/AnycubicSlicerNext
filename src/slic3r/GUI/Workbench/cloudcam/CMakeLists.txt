# acnext-cloudcam: the cloud camera helper (see README.md). Linux only. It is compiled against the headers of Agora's
# native Linux RTC SDK and loads the SDK at run time; nothing of the SDK is linked or kept in this repository.
# Point ACNEXT_AGORA_SDK_DIR (CMake cache variable or environment variable at configure time) at an unpacked SDK
# (the folder that contains include/IAgoraService.h, e.g. <zip>/agora_sdk). Without it the helper is skipped and the
# app shows the cloud camera as unavailable.
set(ACNEXT_AGORA_SDK_DIR "$ENV{ACNEXT_AGORA_SDK_DIR}" CACHE PATH "Unpacked Agora native Linux RTC SDK (headers only are used); empty = skip the cloud camera helper")

if (ACNEXT_AGORA_SDK_DIR AND EXISTS "${ACNEXT_AGORA_SDK_DIR}/include/IAgoraService.h")
    message(STATUS "Cloud camera helper: using Agora SDK headers from ${ACNEXT_AGORA_SDK_DIR}/include")
    add_executable(acnext-cloudcam acnext_cloudcam.cpp)
    target_include_directories(acnext-cloudcam PRIVATE "${ACNEXT_AGORA_SDK_DIR}/include")
    target_compile_options(acnext-cloudcam PRIVATE -Wno-deprecated-declarations)
    target_link_libraries(acnext-cloudcam PRIVATE ${CMAKE_DL_LIBS} Threads::Threads)
    # Next to the slicer binary, where the app looks for it.
    if (CMAKE_CONFIGURATION_TYPES)
        set_target_properties(acnext-cloudcam PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${ACNEXT_CLOUDCAM_OUTPUT_DIR}/$<CONFIG>")
    else ()
        set_target_properties(acnext-cloudcam PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${ACNEXT_CLOUDCAM_OUTPUT_DIR}")
    endif ()
    install(TARGETS acnext-cloudcam RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
    set(ACNEXT_CLOUDCAM_BUILT ON PARENT_SCOPE)
else ()
    message(STATUS "Cloud camera helper: skipped (set ACNEXT_AGORA_SDK_DIR to an unpacked Agora native Linux SDK to build it)")
endif ()

idf_component_register(
    SRCS
        "ack_tracker.cpp"
        "alarm.cpp"
        "app_main.cpp"
        "camera.cpp"
        "drowsiness.cpp"
        "face_detector.cpp"
        "geometry.cpp"
        "eye_state.cpp"
        "eye_quality.cpp"
        "http_api.cpp"
        "json_writer.cpp"
        "landmark.cpp"
        "mqtt_sink.cpp"
        "net.cpp"
        "nod.cpp"
        "peer.cpp"
        "pnp.cpp"
        "reporter.cpp"
        "tcp_link.cpp"
        "udp_sink.cpp"
        "yawn.cpp"
    INCLUDE_DIRS
        "."
    REQUIRES
        esp_driver_gpio
        esp_event
        esp_http_server
        esp_netif
        esp_timer
        esp_wifi
        lwip
        mqtt
        nvs_flash
)

# ---------------------------------------------------------------------------
# Embed the .espdl models into the app image (RODATA).
#
# Symbol names are derived from the file name, every non-alphanumeric byte
# replaced by '_':  human_face_detect_msr_s8_v1.espdl
#               -> _binary_human_face_detect_msr_s8_v1_espdl_start
#
# We embed two *separate* single-model files and instantiate the MSR/MNP
# postprocessors directly, instead of using esp-dl's HumanFaceDetect wrapper:
# the wrapper needs one packed multi-model .espdl plus its own Kconfig.
# ---------------------------------------------------------------------------
set(MODELS_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../models)

foreach(model_file
        human_face_detect_msr_s8_v1.espdl
        human_face_detect_mnp_s8_v1.espdl
        ocec.espdl
        pfld68.espdl)
    if(NOT EXISTS "${MODELS_DIR}/${model_file}")
        message(FATAL_ERROR
            "Model file '${model_file}' not found in ${MODELS_DIR}.\n"
            "  msr/mnp: download from espressif/esp-dl models/human_face_detect/models/s3/\n"
            "  ocec   : python -m tools.deploy.quantize_ocec\n"
            "  pfld68 : copy from reference/prev-project/model/pfld68.espdl")
    endif()
endforeach()

# esp-dl ships target_add_aligned_binary_data() in its fbs_loader component.
idf_build_get_property(component_targets __COMPONENT_TARGETS)
if("___idf_espressif__esp-dl" IN_LIST component_targets)
    idf_component_get_property(espdl_dir espressif__esp-dl COMPONENT_DIR)
elseif("___idf_esp-dl" IN_LIST component_targets)
    idf_component_get_property(espdl_dir esp-dl COMPONENT_DIR)
else()
    message(FATAL_ERROR "esp-dl component not found - is espressif/esp-dl in idf_component.yml?")
endif()
set(cmake_dir ${espdl_dir}/fbs_loader/cmake)
include(${cmake_dir}/utilities.cmake)

target_add_aligned_binary_data(${COMPONENT_LIB} "${MODELS_DIR}/human_face_detect_msr_s8_v1.espdl" BINARY)
target_add_aligned_binary_data(${COMPONENT_LIB} "${MODELS_DIR}/human_face_detect_mnp_s8_v1.espdl" BINARY)
target_add_aligned_binary_data(${COMPONENT_LIB} "${MODELS_DIR}/ocec.espdl" BINARY)
target_add_aligned_binary_data(${COMPONENT_LIB} "${MODELS_DIR}/pfld68.espdl" BINARY)

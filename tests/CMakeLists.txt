add_executable(session_worker_completion_test
    session_worker_completion_test.cpp
)

target_include_directories(session_worker_completion_test PRIVATE
    ${CMAKE_SOURCE_DIR}/src/addon
)

add_test(NAME session_worker_completion_test
    COMMAND session_worker_completion_test
)

add_executable(audio_frame_assembler_test
    audio_frame_assembler_test.cpp
)

target_include_directories(audio_frame_assembler_test PRIVATE
    ${CMAKE_SOURCE_DIR}/src/addon
)

add_test(NAME audio_frame_assembler_test COMMAND audio_frame_assembler_test)

# VADWorker 时长/pre-roll 回归测试：测试文件提供假 SileroVad，不链接真实模型。
add_executable(vad_worker_test
    vad_worker_test.cpp
    ${CMAKE_SOURCE_DIR}/src/addon/vad/vad.cpp
)
target_include_directories(vad_worker_test PRIVATE
    ${CMAKE_SOURCE_DIR}/src/addon
    ${FCITX5_INCLUDE_DIRS}
)
target_compile_definitions(vad_worker_test PRIVATE
    VOICE_INPUT_MODEL_DIR="${VOICE_INPUT_MODEL_DIR}")
target_link_libraries(vad_worker_test PRIVATE ${FCITX5_LIBRARIES})
add_test(NAME vad_worker_test COMMAND vad_worker_test)
set_tests_properties(vad_worker_test PROPERTIES TIMEOUT 30)

add_executable(sherpa_paths_test
    sherpa_paths_test.cpp
    ${CMAKE_SOURCE_DIR}/src/addon/asr/utils/sherpa_paths.cpp
    ${CMAKE_SOURCE_DIR}/src/model_manager/model_paths.cpp
)

target_include_directories(sherpa_paths_test PRIVATE
    ${CMAKE_SOURCE_DIR}/src/addon
    ${CMAKE_SOURCE_DIR}/src/model_manager
    ${FCITX5_INCLUDE_DIRS}
)

target_link_libraries(sherpa_paths_test PRIVATE
    ${FCITX5_LIBRARIES}
)

add_test(NAME sherpa_paths_test COMMAND sherpa_paths_test)
set_tests_properties(sherpa_paths_test PROPERTIES SKIP_RETURN_CODE 77)

add_executable(sherpa_model_verify_test
    sherpa_model_verify_test.cpp
    ${CMAKE_SOURCE_DIR}/src/addon/asr/utils/sherpa_model_verify.cpp
    ${CMAKE_SOURCE_DIR}/src/addon/asr/utils/sherpa_model_resolver.cpp
    ${CMAKE_SOURCE_DIR}/src/model_manager/model_catalog.cpp
    ${CMAKE_SOURCE_DIR}/src/model_manager/model_paths.cpp
    ${CMAKE_SOURCE_DIR}/src/model_manager/sha256.cpp
)
target_include_directories(sherpa_model_verify_test PRIVATE
    ${CMAKE_SOURCE_DIR}/src/addon
    ${CMAKE_SOURCE_DIR}/src/model_manager
)
target_link_libraries(sherpa_model_verify_test PRIVATE OpenSSL::Crypto)
add_test(NAME sherpa_model_verify_test COMMAND sherpa_model_verify_test)

add_executable(model_manager_config_test model_manager_config_test.cpp)
target_include_directories(model_manager_config_test PRIVATE
    ${CMAKE_SOURCE_DIR}/src/addon
    ${FCITX5_INCLUDE_DIRS}
)
target_link_libraries(model_manager_config_test PRIVATE ${FCITX5_LIBRARIES})
add_test(NAME model_manager_config_test COMMAND model_manager_config_test)

if(SHERPA_ONNX_FOUND)
    set(MODEL_MANAGER_TEST_SOURCES
        ${CMAKE_SOURCE_DIR}/src/model_manager/model_catalog.cpp
        ${CMAKE_SOURCE_DIR}/src/model_manager/model_paths.cpp
        ${CMAKE_SOURCE_DIR}/src/model_manager/sha256.cpp
        ${CMAKE_SOURCE_DIR}/src/model_manager/fs_safe.cpp
        ${CMAKE_SOURCE_DIR}/src/model_manager/safe_remove.cpp
        ${CMAKE_SOURCE_DIR}/src/model_manager/archive_extract.cpp
        ${CMAKE_SOURCE_DIR}/src/model_manager/install_lock.cpp
        ${CMAKE_SOURCE_DIR}/src/model_manager/install_events.cpp
        ${CMAKE_SOURCE_DIR}/src/model_manager/installed_model.cpp
    )
    # 6 个 model_manager_* 测试共享的源文件：作为 OBJECT library 只编译一次，
    # 各测试目标以 $<TARGET_OBJECTS:...> 复用；child/publish 的额外源仍留在各自目标。
    add_library(model_manager_test_objects OBJECT ${MODEL_MANAGER_TEST_SOURCES})
    target_include_directories(model_manager_test_objects PRIVATE
        ${CMAKE_SOURCE_DIR}/src/model_manager
        ${CMAKE_SOURCE_DIR}/tests
        ${JSONCPP_INCLUDE_DIRS}
    )
    target_link_libraries(model_manager_test_objects PRIVATE
        LibArchive::LibArchive OpenSSL::Crypto ${JSONCPP_LIBRARIES} ${CMAKE_DL_LIBS})
    foreach(test_name model_manager_test model_manager_extract_test model_manager_fs_test model_manager_child_test model_manager_publish_test model_manager_safe_remove_test)
        add_executable(${test_name} ${test_name}.cpp
            $<TARGET_OBJECTS:model_manager_test_objects>)
        if(test_name STREQUAL "model_manager_child_test")
            target_sources(${test_name} PRIVATE
                ${CMAKE_SOURCE_DIR}/src/model_manager/trial_load.cpp)
        endif()
        if(test_name STREQUAL "model_manager_publish_test")
            target_sources(${test_name} PRIVATE
                ${CMAKE_SOURCE_DIR}/src/model_manager/publish.cpp)
        endif()
        target_include_directories(${test_name} PRIVATE
            ${CMAKE_SOURCE_DIR}/src/model_manager
            ${CMAKE_SOURCE_DIR}/tests
            ${JSONCPP_INCLUDE_DIRS}
        )
        target_link_libraries(${test_name} PRIVATE
            LibArchive::LibArchive OpenSSL::Crypto ${JSONCPP_LIBRARIES} ${CMAKE_DL_LIBS})
        add_test(NAME ${test_name} COMMAND ${test_name})
        set_tests_properties(${test_name} PROPERTIES TIMEOUT 30)
    endforeach()
    add_test(NAME model_manager_status_absent
        COMMAND ${CMAKE_COMMAND} -E env
            "XDG_DATA_HOME=${CMAKE_CURRENT_BINARY_DIR}/model-status-absent"
            $<TARGET_FILE:voice-input-model-installer>
            --check-model offline-x-asr)
    set_tests_properties(model_manager_status_absent PROPERTIES
        PASS_REGULAR_EXPRESSION "\"state\":\"absent\""
        TIMEOUT 10)
    add_test(NAME model_manager_status_unknown
        COMMAND $<TARGET_FILE:voice-input-model-installer> --check-model unknown)
    set_tests_properties(model_manager_status_unknown PROPERTIES
        WILL_FAIL TRUE TIMEOUT 10)
endif()

add_executable(engine_backend_prepare_test engine_backend_prepare_test.cpp)
target_include_directories(engine_backend_prepare_test PRIVATE
    ${CMAKE_SOURCE_DIR}/src/addon ${FCITX5_INCLUDE_DIRS})
target_link_libraries(engine_backend_prepare_test PRIVATE
    "-Wl,$<TARGET_FILE:voice-input-addon>" ${FCITX5_LIBRARIES})
add_dependencies(engine_backend_prepare_test voice-input-addon)
add_test(NAME engine_backend_prepare_test COMMAND engine_backend_prepare_test)
set_tests_properties(engine_backend_prepare_test PROPERTIES TIMEOUT 30)

add_executable(engine_backend_switch_test engine_backend_switch_test.cpp)
target_include_directories(engine_backend_switch_test PRIVATE
    ${CMAKE_SOURCE_DIR}/src/addon ${FCITX5_INCLUDE_DIRS})
target_link_libraries(engine_backend_switch_test PRIVATE
    "-Wl,$<TARGET_FILE:voice-input-addon>" ${FCITX5_LIBRARIES})
add_dependencies(engine_backend_switch_test voice-input-addon)
foreach(scenario cloud-sync inactive-subconfig model-notify-inactive switch-fail
                 status-readonly model-notify-active reload-fail-keeps-old
                 destroy-while-loading rapid-local-cloud-local switch-away-status
                 local-switch-rotation cloud-switch-rotation
                 local-reload-rotation reload-config)
    add_test(NAME engine_backend_${scenario}
        COMMAND engine_backend_switch_test ${scenario})
    set_tests_properties(engine_backend_${scenario} PROPERTIES TIMEOUT 10)
endforeach()

add_executable(engine_llm_hot_reload_test engine_llm_hot_reload_test.cpp)
target_include_directories(engine_llm_hot_reload_test PRIVATE
    ${CMAKE_SOURCE_DIR}/src/addon ${FCITX5_INCLUDE_DIRS})
target_link_libraries(engine_llm_hot_reload_test PRIVATE
    "-Wl,$<TARGET_FILE:voice-input-addon>" ${FCITX5_LIBRARIES})
add_dependencies(engine_llm_hot_reload_test voice-input-addon)
add_test(NAME engine_llm_hot_reload_test COMMAND engine_llm_hot_reload_test)
set_tests_properties(engine_llm_hot_reload_test PROPERTIES TIMEOUT 10)

add_executable(llm_request_cancellation_test
    llm_request_cancellation_test.cpp
    ${CMAKE_SOURCE_DIR}/src/addon/llm/llm_client.cpp
)

target_include_directories(llm_request_cancellation_test PRIVATE
    ${CMAKE_SOURCE_DIR}/src/addon
    ${FCITX5_INCLUDE_DIRS}
    ${JSONCPP_INCLUDE_DIRS}
    ${CURL_INCLUDE_DIRS}
)

target_link_libraries(llm_request_cancellation_test PRIVATE
    ${FCITX5_LIBRARIES}
    ${JSONCPP_LIBRARIES}
    CURL::libcurl
)

add_test(NAME llm_request_cancellation_test
    COMMAND llm_request_cancellation_test
)

add_executable(asr_ordering_test
    asr_ordering_test.cpp
    ${CMAKE_SOURCE_DIR}/src/addon/asr/asr_engine.cpp
)

target_include_directories(asr_ordering_test PRIVATE
    ${CMAKE_SOURCE_DIR}/src/addon
)

add_test(NAME asr_ordering_test COMMAND asr_ordering_test)

add_executable(result_coordinator_test
    result_coordinator_test.cpp
    ${CMAKE_SOURCE_DIR}/src/addon/pipeline/result_coordinator.cpp
    ${CMAKE_SOURCE_DIR}/src/addon/llm/llm_client.cpp
)

target_include_directories(result_coordinator_test PRIVATE
    ${CMAKE_SOURCE_DIR}/src/addon
    ${FCITX5_INCLUDE_DIRS}
    ${JSONCPP_INCLUDE_DIRS}
    ${CURL_INCLUDE_DIRS}
)

target_link_libraries(result_coordinator_test PRIVATE
    ${FCITX5_LIBRARIES}
    ${JSONCPP_LIBRARIES}
    CURL::libcurl
)

add_test(NAME result_coordinator_test COMMAND result_coordinator_test)

add_executable(realtime_terminal_state_test
    realtime_terminal_state_test.cpp
)

target_include_directories(realtime_terminal_state_test PRIVATE
    ${CMAKE_SOURCE_DIR}/src/addon
    ${FCITX5_INCLUDE_DIRS}
)
target_link_libraries(realtime_terminal_state_test PRIVATE
    ${FCITX5_LIBRARIES}
)

add_test(NAME realtime_terminal_state_test
    COMMAND realtime_terminal_state_test
)

# 以下 4 个 WS 测试目标（ws_frame_reassembly / ws_send_budget /
# ws_invalid_response / ws_worker_boundary）共用的 ASR 源码，作为 OBJECT
# library 只编译一次，再由各目标以 $<TARGET_OBJECTS:...> 复用。
# include dirs 与链接库按原目标取值，保证共享源码的编译环境不变。
add_library(ws_asr_test_objects OBJECT
    ${CMAKE_SOURCE_DIR}/src/addon/asr/realtime_asr.cpp
    ${CMAKE_SOURCE_DIR}/src/addon/asr/volcengine_asr.cpp
    ${CMAKE_SOURCE_DIR}/src/addon/asr/asr_engine.cpp
    ${CMAKE_SOURCE_DIR}/src/addon/asr/utils/base64.cpp
)

target_include_directories(ws_asr_test_objects PRIVATE
    ${CMAKE_SOURCE_DIR}/src/addon
    ${FCITX5_INCLUDE_DIRS}
    ${JSONCPP_INCLUDE_DIRS}
    ${CURL_INCLUDE_DIRS}
)

target_link_libraries(ws_asr_test_objects PRIVATE
    ${FCITX5_LIBRARIES}
    ${JSONCPP_LIBRARIES}
    CURL::libcurl
    ZLIB::ZLIB
)

add_executable(ws_frame_reassembly_test
    ws_frame_reassembly_test.cpp
    $<TARGET_OBJECTS:ws_asr_test_objects>
)

target_include_directories(ws_frame_reassembly_test PRIVATE
    ${CMAKE_SOURCE_DIR}/src/addon
    ${FCITX5_INCLUDE_DIRS}
    ${JSONCPP_INCLUDE_DIRS}
    ${CURL_INCLUDE_DIRS}
)

target_link_libraries(ws_frame_reassembly_test PRIVATE
    ${FCITX5_LIBRARIES}
    ${JSONCPP_LIBRARIES}
    CURL::libcurl
    ZLIB::ZLIB
)

add_test(NAME ws_frame_reassembly_test COMMAND ws_frame_reassembly_test)
set_tests_properties(ws_frame_reassembly_test PROPERTIES TIMEOUT 120)

add_executable(ws_send_budget_test
    ws_send_budget_test.cpp
    # mistral_asr.cpp 仅本目标使用（mistral_session_test 另有独立副本），
    # 不进入共享 OBJECT library，留在目标内编译。
    ${CMAKE_SOURCE_DIR}/src/addon/asr/mistral_asr.cpp
    $<TARGET_OBJECTS:ws_asr_test_objects>
)

target_include_directories(ws_send_budget_test PRIVATE
    ${CMAKE_SOURCE_DIR}/src/addon
    ${FCITX5_INCLUDE_DIRS}
    ${JSONCPP_INCLUDE_DIRS}
    ${CURL_INCLUDE_DIRS}
)

target_link_libraries(ws_send_budget_test PRIVATE
    ${FCITX5_LIBRARIES}
    ${JSONCPP_LIBRARIES}
    CURL::libcurl
    ZLIB::ZLIB
)

add_test(NAME ws_send_budget_test COMMAND ws_send_budget_test)
# 缺陷回归时会挂死（发送循环无截止时间）；超时使其以失败而非挂起结束
set_tests_properties(ws_send_budget_test PROPERTIES TIMEOUT 90)

add_executable(ordered_buffer_stall_test
    ordered_buffer_stall_test.cpp
    ${CMAKE_SOURCE_DIR}/src/addon/pipeline/result_coordinator.cpp
    ${CMAKE_SOURCE_DIR}/src/addon/llm/llm_client.cpp
)

target_include_directories(ordered_buffer_stall_test PRIVATE
    ${CMAKE_SOURCE_DIR}/src/addon
    ${FCITX5_INCLUDE_DIRS}
    ${JSONCPP_INCLUDE_DIRS}
    ${CURL_INCLUDE_DIRS}
)

target_link_libraries(ordered_buffer_stall_test PRIVATE
    ${FCITX5_LIBRARIES}
    ${JSONCPP_LIBRARIES}
    CURL::libcurl
)

add_test(NAME ordered_buffer_stall_test COMMAND ordered_buffer_stall_test)

add_executable(realtime_commit_tracking_test
    realtime_commit_tracking_test.cpp
)

target_include_directories(realtime_commit_tracking_test PRIVATE
    ${CMAKE_SOURCE_DIR}/src/addon
)

add_test(NAME realtime_commit_tracking_test COMMAND realtime_commit_tracking_test)

add_executable(realtime_commit_e2e_test
    realtime_commit_e2e_test.cpp
    ${CMAKE_SOURCE_DIR}/src/addon/asr/realtime_asr.cpp
    ${CMAKE_SOURCE_DIR}/src/addon/asr/asr_engine.cpp
    ${CMAKE_SOURCE_DIR}/src/addon/asr/utils/base64.cpp
)

target_include_directories(realtime_commit_e2e_test PRIVATE
    ${CMAKE_SOURCE_DIR}/src/addon
    ${FCITX5_INCLUDE_DIRS}
    ${JSONCPP_INCLUDE_DIRS}
    ${CURL_INCLUDE_DIRS}
)

target_link_libraries(realtime_commit_e2e_test PRIVATE
    ${FCITX5_LIBRARIES}
    ${JSONCPP_LIBRARIES}
    CURL::libcurl
)

add_test(NAME realtime_commit_e2e_test COMMAND realtime_commit_e2e_test)
set_tests_properties(realtime_commit_e2e_test PROPERTIES TIMEOUT 90)

add_executable(deepseek_protocol_test
    deepseek_protocol_test.cpp
    ${CMAKE_SOURCE_DIR}/src/addon/asr/utils/wav_encoder.cpp
)

target_include_directories(deepseek_protocol_test PRIVATE
    ${CMAKE_SOURCE_DIR}/src/addon
)

add_test(NAME deepseek_protocol_test COMMAND deepseek_protocol_test)

add_executable(chat_asr_request_test
    chat_asr_request_test.cpp
    ${CMAKE_SOURCE_DIR}/src/addon/asr/utils/chat_asr_request.cpp
)

target_include_directories(chat_asr_request_test PRIVATE
    ${CMAKE_SOURCE_DIR}/src/addon
    ${JSONCPP_INCLUDE_DIRS}
)

target_link_libraries(chat_asr_request_test PRIVATE
    ${JSONCPP_LIBRARIES}
)

add_test(NAME chat_asr_request_test COMMAND chat_asr_request_test)

add_executable(engine_ui_lifecycle_test engine_ui_lifecycle_test.cpp)
target_include_directories(engine_ui_lifecycle_test PRIVATE
    ${CMAKE_SOURCE_DIR}/src/addon
    ${FCITX5_INCLUDE_DIRS}
)
# MODULE targets cannot be linked by target name. Pass the absolute file to the
# linker without CMake's SONAME inference, so LD_LIBRARY_PATH cannot select an
# installed addon. The executable substitutes the public Pipeline boundary.
target_link_libraries(engine_ui_lifecycle_test PRIVATE
    "-Wl,$<TARGET_FILE:voice-input-addon>"
    ${FCITX5_LIBRARIES}
)
add_dependencies(engine_ui_lifecycle_test voice-input-addon)
foreach(scenario destroy live active-destroy reactivate pending-switch focus-out focus-resume focus-close focus-dead-close focus-unrelated-switch focus-other-voice-switch focus-other-voice-deactivate)
    foreach(directory config data cache)
        file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/ui-${scenario}/${directory}/conf")
    endforeach()
    add_test(NAME engine_ui_${scenario}
        COMMAND engine_ui_lifecycle_test ${scenario})
    set_tests_properties(engine_ui_${scenario} PROPERTIES
        TIMEOUT 5
        ENVIRONMENT "XDG_CONFIG_HOME=${CMAKE_CURRENT_BINARY_DIR}/ui-${scenario}/config;XDG_DATA_HOME=${CMAKE_CURRENT_BINARY_DIR}/ui-${scenario}/data;XDG_CACHE_HOME=${CMAKE_CURRENT_BINARY_DIR}/ui-${scenario}/cache"
    )
endforeach()

# ── WS 非法服务端消息回归（仅追加，不影响上方 UI 测试块）──────────
add_executable(ws_invalid_response_test
    ws_invalid_response_test.cpp
    $<TARGET_OBJECTS:ws_asr_test_objects>
)

target_include_directories(ws_invalid_response_test PRIVATE
    ${CMAKE_SOURCE_DIR}/src/addon
    ${FCITX5_INCLUDE_DIRS}
    ${JSONCPP_INCLUDE_DIRS}
    ${CURL_INCLUDE_DIRS}
)

target_link_libraries(ws_invalid_response_test PRIVATE
    ${FCITX5_LIBRARIES}
    ${JSONCPP_LIBRARIES}
    CURL::libcurl
    ZLIB::ZLIB
)

add_test(NAME ws_invalid_response_realtime COMMAND ws_invalid_response_test realtime)
add_test(NAME ws_invalid_response_volcengine COMMAND ws_invalid_response_test volcengine)
set_tests_properties(ws_invalid_response_realtime ws_invalid_response_volcengine
    PROPERTIES
    TIMEOUT 60
    SKIP_RETURN_CODE 77
    ENVIRONMENT "NO_PROXY=127.0.0.1;no_proxy=127.0.0.1"
)

add_executable(ws_worker_boundary_test
    ws_worker_boundary_test.cpp
    $<TARGET_OBJECTS:ws_asr_test_objects>
)
target_include_directories(ws_worker_boundary_test PRIVATE
    ${CMAKE_SOURCE_DIR}/src/addon
    ${FCITX5_INCLUDE_DIRS}
    ${JSONCPP_INCLUDE_DIRS}
    ${CURL_INCLUDE_DIRS}
)
target_link_libraries(ws_worker_boundary_test PRIVATE
    ${FCITX5_LIBRARIES}
    ${JSONCPP_LIBRARIES}
    CURL::libcurl
    ZLIB::ZLIB
)
foreach(backend realtime volcengine)
    set(boundary_scenarios partial unknown error final)
    if(backend STREQUAL "volcengine")
        list(APPEND boundary_scenarios empty-ack)
    endif()
    foreach(scenario IN LISTS boundary_scenarios)
        add_test(NAME ws_worker_${backend}_${scenario}
            COMMAND ws_worker_boundary_test ${backend} ${scenario})
        set_tests_properties(ws_worker_${backend}_${scenario} PROPERTIES
            TIMEOUT 8
            SKIP_RETURN_CODE 77
            ENVIRONMENT "NO_PROXY=127.0.0.1;no_proxy=127.0.0.1"
        )
    endforeach()
endforeach()

# ── PulseAudio 录音源路由与异步停止回归（issue #54 / #95）──────────
# 真实 capture 编入测试目标（在真实 dlopen 边界运行 Start/Stop），不链接
# libpulse——dlopen 由 capture 自身完成，测试可执行文件不感知假库。
# 假库与假 pactl 只写入构建目录；测试子进程经 LD_LIBRARY_PATH / PATH 加载，
# 绝不安装或覆盖系统库，也不接触真实音频服务/设备/网络。
if(PULSE_FOUND)
add_library(fake_pulse SHARED
    support/fake_pulse.cpp
)
set_target_properties(fake_pulse PROPERTIES
    PREFIX "lib"
    OUTPUT_NAME "pulse"
    SUFFIX ".so.0"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/fake-pulse"
)
target_include_directories(fake_pulse PRIVATE
    ${PULSE_INCLUDE_DIRS}
)

set(FAKE_PACTL_DIR "${CMAKE_CURRENT_BINARY_DIR}/fake-pactl")
file(MAKE_DIRECTORY "${FAKE_PACTL_DIR}")
# 输出 issue #54 的两条源（内置排前、USB 在后），并记录被调用。
# 修复后不应再有 pactl 子进程，标记文件不会出现。
file(WRITE "${FAKE_PACTL_DIR}/pactl" "#!/bin/sh
[ -n \"\$PULSE_FAKE_PACTL_MARKER\" ] || exit 3
printf 'called\\n' >> \"\$PULSE_FAKE_PACTL_MARKER\"
printf '42\\talsa_input.pci-0000_00_1f.3.analog-stereo\\tmodule-alsa-card.c\\ts16le 2ch 48000Hz\\tRUNNING\\n'
printf '43\\talsa_input.usb-C-Media_Electronics_Inc._USB_Audio_Device-00.mono-fallback\\tmodule-alsa-card.c\\ts16le 1ch 48000Hz\\tRUNNING\\n'
")
file(CHMOD "${FAKE_PACTL_DIR}/pactl" PERMISSIONS
    OWNER_READ OWNER_WRITE OWNER_EXECUTE
    GROUP_READ GROUP_EXECUTE
    WORLD_READ WORLD_EXECUTE
)

add_executable(pulse_capture_routing_test
    pulse_capture_routing_test.cpp
    ${CMAKE_SOURCE_DIR}/src/addon/capture/pulse_audio_capture.cpp
)
target_include_directories(pulse_capture_routing_test PRIVATE
    ${CMAKE_SOURCE_DIR}/src/addon
    ${FCITX5_INCLUDE_DIRS}
    ${PULSE_INCLUDE_DIRS}
)
target_link_libraries(pulse_capture_routing_test PRIVATE
    ${FCITX5_LIBRARIES}
    ${CMAKE_DL_LIBS}
)
add_dependencies(pulse_capture_routing_test fake_pulse)

add_test(NAME pulse_capture_routing_test
    COMMAND pulse_capture_routing_test
        "${CMAKE_CURRENT_BINARY_DIR}/fake-pulse"
        "${FAKE_PACTL_DIR}")
set_tests_properties(pulse_capture_routing_test PROPERTIES TIMEOUT 30)

add_executable(pipeline_capture_lifecycle_test pipeline_capture_lifecycle_test.cpp)
target_include_directories(pipeline_capture_lifecycle_test PRIVATE
    ${CMAKE_SOURCE_DIR}/src/addon
    ${FCITX5_INCLUDE_DIRS}
    ${PULSE_INCLUDE_DIRS}
)
# As in the engine lifecycle fixture, substitute the external model boundary
# while executing the real addon. The fake audio library is test-only.
target_link_libraries(pipeline_capture_lifecycle_test PRIVATE
    "-Wl,$<TARGET_FILE:voice-input-addon>"
    ${FCITX5_LIBRARIES}
    fake_pulse
)
add_dependencies(pipeline_capture_lifecycle_test voice-input-addon)
add_test(NAME pipeline_capture_lifecycle_test COMMAND pipeline_capture_lifecycle_test)
set_tests_properties(pipeline_capture_lifecycle_test PROPERTIES TIMEOUT 10)
endif()

include(pipewire_capture_tests.cmake)

# ── Mistral Realtime 会话回归（交互式本地 WS 夹具）──────────────
add_executable(mistral_session_test
    mistral_session_test.cpp
    ${CMAKE_SOURCE_DIR}/src/addon/asr/mistral_asr.cpp
    ${CMAKE_SOURCE_DIR}/src/addon/asr/asr_engine.cpp
    ${CMAKE_SOURCE_DIR}/src/addon/asr/utils/base64.cpp
)

target_include_directories(mistral_session_test PRIVATE
    ${CMAKE_SOURCE_DIR}/src/addon
    ${FCITX5_INCLUDE_DIRS}
    ${JSONCPP_INCLUDE_DIRS}
    ${CURL_INCLUDE_DIRS}
)

target_link_libraries(mistral_session_test PRIVATE
    ${FCITX5_LIBRARIES}
    ${JSONCPP_LIBRARIES}
    CURL::libcurl
)

foreach(scenario
    http-401 http-404 normal nested-error error-message-dict
    invalid-text-array invalid-root invalid-message-array
    close-after-delta-end callback-throw-partial callback-throw-final
    callback-throw-error cancel silent-no-created
    end-during-handshake end-during-retry-transient-503 end-before-created-delayed)
    add_test(NAME mistral_session_${scenario}
        COMMAND mistral_session_test ${scenario})
    set_tests_properties(mistral_session_${scenario} PROPERTIES
        TIMEOUT 30
        SKIP_RETURN_CODE 77
        ENVIRONMENT "NO_PROXY=127.0.0.1;no_proxy=127.0.0.1"
    )
endforeach()

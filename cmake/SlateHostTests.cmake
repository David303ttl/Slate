# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
set(SLATE_HOST_PARAMETER_DIR "${CMAKE_CURRENT_SOURCE_DIR}/firmware/generated/parameters"
    CACHE PATH "Generated parameter artifacts for the host build")
set(SLATE_HOST_TEST_INCLUDE_DIRS
    "${CMAKE_CURRENT_SOURCE_DIR}/firmware/common"
    "${CMAKE_CURRENT_SOURCE_DIR}/firmware/core"
    "${CMAKE_CURRENT_SOURCE_DIR}/firmware/engines"
    "${SLATE_HOST_PARAMETER_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}/firmware/generated/common"
    "${CMAKE_CURRENT_SOURCE_DIR}/firmware/generated/midi"
    "${CMAKE_CURRENT_SOURCE_DIR}/firmware/generated/wavetables"
    "${CMAKE_CURRENT_SOURCE_DIR}/firmware/generated/dsp"
    "${CMAKE_CURRENT_SOURCE_DIR}/firmware/platform"
    "${CMAKE_CURRENT_SOURCE_DIR}/firmware/application"
    "${CMAKE_CURRENT_SOURCE_DIR}/firmware/boot"
    "${CMAKE_CURRENT_SOURCE_DIR}/firmware/bootloader"
    "${CMAKE_CURRENT_SOURCE_DIR}/firmware/generated/boot"
    "${CMAKE_CURRENT_SOURCE_DIR}/firmware/generated/target"
    "${CMAKE_CURRENT_SOURCE_DIR}/firmware/generated/diagnostics"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/host"
)

function(slate_host_configure target)
    target_include_directories(${target} PRIVATE ${SLATE_HOST_TEST_INCLUDE_DIRS})
    slate_apply_compile_profile(${target} "host" "${SLATE_HOST_COMPILE_PROFILE}")
    # Contraction and fast math stay off, so renders match unoptimized output bit for bit. Asserts stay active.
    # Inlined bounds guards trigger false array-bounds reports here. The ARM build keeps that diagnostic.
    target_compile_options(${target} PRIVATE -O2 -Wno-array-bounds)
    target_compile_definitions(${target} PRIVATE SLATE_CPU_DATA= SLATE_CPU_TABLE= SLATE_SRAM2_DATA=)
endfunction()

function(slate_host_objects target)
    add_library(${target} OBJECT ${ARGN})
    slate_host_configure(${target})
endfunction()

function(slate_host_library target)
    add_library(${target} STATIC ${ARGN})
    slate_host_configure(${target})
endfunction()

function(slate_host_program target)
    cmake_parse_arguments(TEST "NO_RUN" "" "" ${ARGN})
    add_executable(${target} ${TEST_UNPARSED_ARGUMENTS})
    slate_host_configure(${target})
    if(NOT TEST_NO_RUN)
        add_custom_target(${target}_run
            COMMAND $<TARGET_FILE:${target}>
            DEPENDS ${target}
            WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
            VERBATIM)
        set_property(GLOBAL APPEND PROPERTY SLATE_HOST_RUN_TARGETS ${target}_run)
    endif()
endfunction()

set(SLATE_FIRMWARE "${CMAKE_CURRENT_SOURCE_DIR}/firmware")
set(SLATE_HOST_TESTS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/tests/host")
set(SLATE_HOST_CHECK_TEMPLATES "${CMAKE_CURRENT_SOURCE_DIR}/tools/slate_tools/checks/templates")
slate_host_library(slate_host_test_main "${SLATE_HOST_TESTS_DIR}/host_test_main.cpp")

foreach(name reset control firmware flash reset_capture platform)
    configure_file("${SLATE_HOST_CHECK_TEMPLATES}/boot_${name}_test.cpp.in"
        "${CMAKE_CURRENT_BINARY_DIR}/boot_${name}_test.cpp" COPYONLY)
endforeach()

slate_host_objects(slate_host_parameters
    "${SLATE_HOST_PARAMETER_DIR}/parameters.cpp"
    "${SLATE_FIRMWARE}/core/parameter_controls.cpp")
slate_host_objects(slate_host_shared_pitch
    "${SLATE_FIRMWARE}/core/shared_pitch.cpp")
slate_host_library(slate_host_sha256 "${SLATE_FIRMWARE}/common/sha256.cpp")
slate_host_library(slate_host_wavetable_assets "${SLATE_FIRMWARE}/common/wavetable_assets.cpp")
target_link_libraries(slate_host_wavetable_assets PUBLIC slate_host_sha256)
slate_host_objects(slate_host_image_admission "${SLATE_FIRMWARE}/boot/image_admission.cpp")
target_link_libraries(slate_host_image_admission PUBLIC slate_host_sha256)
slate_host_library(slate_host_wavetable_source "${SLATE_FIRMWARE}/engines/wavetable_source.cpp")
slate_host_library(slate_host_wavetable_source_timing "${SLATE_FIRMWARE}/engines/wavetable_source.cpp")
target_compile_definitions(slate_host_wavetable_source_timing PRIVATE SLATE_TIMING=1)
slate_host_library(slate_host_wavetable_source_portable "${SLATE_FIRMWARE}/engines/wavetable_source.cpp")
target_compile_options(slate_host_wavetable_source_portable PRIVATE
    -U__BYTE_ORDER__ -D__BYTE_ORDER__=__ORDER_BIG_ENDIAN__)
slate_host_objects(slate_host_wavetable_engine "${SLATE_FIRMWARE}/engines/wavetable_engine.cpp")
target_link_libraries(slate_host_wavetable_engine PUBLIC slate_host_wavetable_source)
slate_host_objects(slate_host_wavetable_engine_timing "${SLATE_FIRMWARE}/engines/wavetable_engine.cpp")
target_compile_definitions(slate_host_wavetable_engine_timing PRIVATE SLATE_TIMING=1)
target_link_libraries(slate_host_wavetable_engine_timing PUBLIC slate_host_wavetable_source_timing)
slate_host_library(slate_host_fm_source
    "${SLATE_FIRMWARE}/engines/fm_source.cpp" "${SLATE_FIRMWARE}/core/operator_envelope.cpp")
slate_host_objects(slate_host_kick_engine "${SLATE_FIRMWARE}/engines/kick_engine.cpp")
slate_host_objects(slate_host_kick_engine_timing "${SLATE_FIRMWARE}/engines/kick_engine.cpp")
target_compile_definitions(slate_host_kick_engine_timing PRIVATE SLATE_TIMING=1)
slate_host_objects(slate_host_fm_engine "${SLATE_FIRMWARE}/engines/fm_engine.cpp")
target_link_libraries(slate_host_fm_engine PUBLIC slate_host_fm_source)
slate_host_objects(slate_host_fm_engine_timing "${SLATE_FIRMWARE}/engines/fm_engine.cpp")
target_compile_definitions(slate_host_fm_engine_timing PRIVATE SLATE_TIMING=1)
target_link_libraries(slate_host_fm_engine_timing PUBLIC slate_host_fm_source)
slate_host_objects(slate_host_synthesis_kernel
    "${SLATE_FIRMWARE}/core/synthesis_kernel.cpp"
    "${SLATE_FIRMWARE}/core/control_preparation.cpp"
    "${SLATE_FIRMWARE}/core/modulation_program.cpp"
    "${SLATE_FIRMWARE}/common/modulation_routes.cpp"
    "${SLATE_FIRMWARE}/core/modulation_sources.cpp"
    "${SLATE_FIRMWARE}/core/output_gain.cpp"
    "${SLATE_FIRMWARE}/engines/sub_controls.cpp")
target_link_libraries(slate_host_synthesis_kernel PUBLIC slate_host_wavetable_assets slate_host_sha256)
slate_host_objects(slate_host_envelope
    "${SLATE_FIRMWARE}/core/envelope.cpp")
slate_host_objects(slate_host_envelope_timing
    "${SLATE_FIRMWARE}/core/envelope.cpp")
target_compile_definitions(slate_host_envelope_timing PRIVATE SLATE_TIMING=1)
slate_host_objects(slate_host_envelope_testing
    "${SLATE_FIRMWARE}/core/envelope.cpp")
target_compile_definitions(slate_host_envelope_testing PRIVATE SLATE_ENVELOPE_TESTING=1 SLATE_TIMING=1)
slate_host_objects(slate_host_sub_pitch
    "${SLATE_FIRMWARE}/engines/articulated_pitch.cpp")
slate_host_objects(slate_host_sub_pitch_timing
    "${SLATE_FIRMWARE}/engines/articulated_pitch.cpp")
target_compile_definitions(slate_host_sub_pitch_timing PRIVATE SLATE_TIMING=1)
slate_host_objects(slate_host_sub_source
    "${SLATE_FIRMWARE}/engines/sub_source.cpp"
    "${SLATE_FIRMWARE}/engines/sub_source_controls.cpp")
slate_host_objects(slate_host_utility_filter
    "${SLATE_FIRMWARE}/core/utility_filter.cpp"
    "${SLATE_FIRMWARE}/core/utility_filter_controls.cpp")
slate_host_objects(slate_host_synthesis_filter
    "${SLATE_FIRMWARE}/core/synthesis_filter.cpp"
    "${SLATE_FIRMWARE}/core/synthesis_filter_controls.cpp")
slate_host_objects(slate_host_utility_filter_timing
    "${SLATE_FIRMWARE}/core/utility_filter.cpp"
    "${SLATE_FIRMWARE}/core/utility_filter_controls.cpp")
target_compile_definitions(slate_host_utility_filter_timing PRIVATE SLATE_TIMING=1)
slate_host_objects(slate_host_synthesis_filter_timing
    "${SLATE_FIRMWARE}/core/synthesis_filter.cpp"
    "${SLATE_FIRMWARE}/core/synthesis_filter_controls.cpp")
target_compile_definitions(slate_host_synthesis_filter_timing PRIVATE SLATE_TIMING=1)
set(SLATE_CONTROL_HOST_LIBRARIES
    slate_host_sub_pitch slate_host_sub_source slate_host_acid_pitch slate_host_acid_controls
    slate_host_envelope slate_host_utility_filter slate_host_synthesis_filter
    slate_host_sub_engine slate_host_acid_engine slate_host_wavetable_engine slate_host_fm_engine slate_host_kick_engine
    slate_host_production_engines)

slate_host_objects(slate_host_sub_engine "${SLATE_FIRMWARE}/engines/sub_engine.cpp")
slate_host_objects(slate_host_sub_engine_timing "${SLATE_FIRMWARE}/engines/sub_engine.cpp")
target_compile_definitions(slate_host_sub_engine_timing PRIVATE SLATE_TIMING=1)
slate_host_objects(slate_host_acid_pitch "${SLATE_FIRMWARE}/engines/acid_pitch.cpp")
slate_host_objects(slate_host_acid_pitch_timing "${SLATE_FIRMWARE}/engines/acid_pitch.cpp")
target_compile_definitions(slate_host_acid_pitch_timing PRIVATE SLATE_TIMING=1)
slate_host_objects(slate_host_acid_controls "${SLATE_FIRMWARE}/engines/acid_controls.cpp")
slate_host_objects(slate_host_acid_engine "${SLATE_FIRMWARE}/engines/acid_engine.cpp")
slate_host_objects(slate_host_acid_engine_timing "${SLATE_FIRMWARE}/engines/acid_engine.cpp")
target_compile_definitions(slate_host_acid_engine_timing PRIVATE SLATE_TIMING=1)
slate_host_objects(slate_host_production_engines "${SLATE_FIRMWARE}/application/production_engines.cpp")
slate_host_objects(slate_host_synthesis_runtime "${SLATE_FIRMWARE}/application/synthesis_runtime.cpp")
slate_host_objects(slate_host_synthesis_runtime_timing "${SLATE_FIRMWARE}/application/synthesis_runtime.cpp")
target_compile_definitions(slate_host_synthesis_runtime_timing PRIVATE SLATE_TIMING=1)
set(SLATE_CONTROL_TIMING_HOST_LIBRARIES ${SLATE_CONTROL_HOST_LIBRARIES})
list(REMOVE_ITEM SLATE_CONTROL_TIMING_HOST_LIBRARIES slate_host_sub_engine slate_host_sub_pitch
    slate_host_acid_engine slate_host_acid_pitch slate_host_wavetable_engine slate_host_fm_engine slate_host_kick_engine slate_host_envelope
    slate_host_utility_filter slate_host_synthesis_filter)
list(APPEND SLATE_CONTROL_TIMING_HOST_LIBRARIES slate_host_sub_engine_timing slate_host_sub_pitch_timing
    slate_host_acid_engine_timing slate_host_acid_pitch_timing slate_host_wavetable_engine_timing
    slate_host_fm_engine_timing slate_host_kick_engine_timing slate_host_envelope_timing
    slate_host_utility_filter_timing slate_host_synthesis_filter_timing)

slate_host_objects(slate_host_midi_service
    "${SLATE_FIRMWARE}/application/midi_service.cpp")
add_library(slate_host_midi_edit_dispatcher STATIC
    "${SLATE_FIRMWARE}/application/midi_edit_dispatcher.cpp")
slate_host_configure(slate_host_midi_edit_dispatcher)
add_library(slate_host_shared_transport STATIC "${SLATE_FIRMWARE}/application/shared_transport.cpp")
slate_host_configure(slate_host_shared_transport)
add_library(slate_host_generated_midi STATIC "${SLATE_FIRMWARE}/application/generated_midi.cpp")
slate_host_configure(slate_host_generated_midi)
target_link_libraries(slate_host_generated_midi PUBLIC slate_host_shared_transport)
add_library(slate_host_sequencer_runtime STATIC
    "${SLATE_FIRMWARE}/application/sequencer_runtime.cpp"
    "${SLATE_FIRMWARE}/application/acid_interpreter.cpp")
slate_host_configure(slate_host_sequencer_runtime)
target_link_libraries(slate_host_sequencer_runtime PUBLIC slate_host_shared_transport)
slate_host_objects(slate_host_direct_midi_owner
    "${SLATE_FIRMWARE}/application/direct_midi_owner.cpp")
slate_host_objects(slate_host_direct_midi_owner_timing
    "${SLATE_FIRMWARE}/application/direct_midi_owner.cpp")
target_compile_definitions(slate_host_direct_midi_owner_timing PRIVATE SLATE_TIMING=1)
slate_host_objects(slate_host_audio_producer
    "${SLATE_FIRMWARE}/application/audio_producer.cpp"
    "${SLATE_FIRMWARE}/application/usb_audio_stream.cpp")
slate_host_objects(slate_host_audio_producer_timing
    "${SLATE_FIRMWARE}/application/audio_producer.cpp"
    "${SLATE_FIRMWARE}/application/usb_audio_stream.cpp")
target_compile_definitions(slate_host_audio_producer_timing PRIVATE SLATE_TIMING=1)
slate_host_objects(slate_host_audio_ring
    "${SLATE_FIRMWARE}/platform/audio_ring.c")
slate_host_objects(slate_host_audio_ring_timing
    "${SLATE_FIRMWARE}/platform/audio_ring.c")
target_compile_definitions(slate_host_audio_ring_timing PRIVATE SLATE_TIMING=1)
slate_host_objects(slate_host_audio_ring_interleaved
    "${SLATE_FIRMWARE}/platform/audio_ring.c")
target_compile_options(slate_host_audio_ring_interleaved PRIVATE
    "-include" "${SLATE_HOST_TESTS_DIR}/audio_atomic_interleaving.h")
slate_host_objects(slate_host_midi_capture
    "${SLATE_FIRMWARE}/platform/midi_capture.c")
target_compile_definitions(slate_host_midi_capture PRIVATE SLATE_MIDI_CAPTURE_TESTING=1)
slate_host_library(slate_host_preset_codec "${SLATE_FIRMWARE}/application/preset_codec.cpp")
target_link_libraries(slate_host_preset_codec PUBLIC slate_host_sequencer_runtime)
foreach(suffix "" _testing _timing)
    slate_host_objects(slate_host_block_handoff${suffix} "${SLATE_FIRMWARE}/application/block_handoff.cpp")
    target_link_libraries(slate_host_block_handoff${suffix} INTERFACE
        slate_host_sequencer_runtime slate_host_shared_transport slate_host_generated_midi slate_host_midi_edit_dispatcher
        slate_host_preset_codec)
endforeach()
slate_host_objects(slate_host_block_handoff_timing_testing "${SLATE_FIRMWARE}/application/block_handoff.cpp")
target_link_libraries(slate_host_block_handoff_timing_testing INTERFACE
    slate_host_sequencer_runtime slate_host_shared_transport slate_host_generated_midi slate_host_midi_edit_dispatcher
    slate_host_preset_codec)
target_compile_definitions(slate_host_block_handoff_timing_testing PRIVATE
    SLATE_TIMING=1 SLATE_BLOCK_HANDOFF_TESTING=1)

slate_host_program(generated_midi "${SLATE_HOST_TESTS_DIR}/generated_midi.cpp")
target_link_libraries(generated_midi PRIVATE slate_host_test_main slate_host_generated_midi slate_host_parameters)

slate_host_program(shared_transport "${SLATE_HOST_TESTS_DIR}/shared_transport.cpp")
target_link_libraries(shared_transport PRIVATE slate_host_test_main)
target_link_libraries(shared_transport PRIVATE slate_host_shared_transport slate_host_parameters)

slate_host_program(shared_boundaries "${SLATE_HOST_TESTS_DIR}/shared_boundaries.cpp")
target_link_libraries(shared_boundaries PRIVATE slate_host_test_main)
slate_host_program(parameters "${SLATE_HOST_TESTS_DIR}/parameters.c")
target_link_libraries(parameters PRIVATE slate_host_parameters)
slate_host_program(preset_host "${SLATE_HOST_TESTS_DIR}/preset_host.cpp" NO_RUN)
target_link_libraries(preset_host PRIVATE slate_host_midi_service slate_host_midi_capture
    slate_host_direct_midi_owner slate_host_block_handoff ${SLATE_CONTROL_HOST_LIBRARIES}
    slate_host_synthesis_kernel slate_host_shared_pitch slate_host_parameters)
slate_host_program(preset_codec "${SLATE_HOST_TESTS_DIR}/preset_codec.cpp")
target_link_libraries(preset_codec PRIVATE slate_host_test_main slate_host_midi_service slate_host_midi_capture
    slate_host_direct_midi_owner slate_host_block_handoff ${SLATE_CONTROL_HOST_LIBRARIES}
    slate_host_synthesis_kernel slate_host_shared_pitch slate_host_parameters)
slate_host_library(slate_host_gain_measurement "${SLATE_HOST_TESTS_DIR}/gain_measurement.cpp")
target_compile_definitions(slate_host_gain_measurement PUBLIC SLATE_GAIN_ANALYSIS=1)
foreach(target slate_host_block_handoff slate_host_sub_engine slate_host_acid_engine slate_host_wavetable_engine
        slate_host_fm_engine slate_host_kick_engine)
    target_link_libraries(${target} PUBLIC slate_host_gain_measurement)
endforeach()
slate_host_program(spsc_cursor "${SLATE_HOST_TESTS_DIR}/spsc_cursor.c")
slate_host_objects(slate_host_fat32 "${SLATE_FIRMWARE}/application/fat32_volume.cpp" "${SLATE_FIRMWARE}/application/fat32.cpp")
slate_host_library(slate_host_wave_storage "${SLATE_FIRMWARE}/application/wavetable_storage.cpp"
    "${SLATE_FIRMWARE}/application/wavetable_residency.cpp")
target_link_libraries(slate_host_wave_storage PUBLIC slate_host_wavetable_assets)
slate_host_program(wavetable_storage_test "${SLATE_HOST_TESTS_DIR}/wavetable_storage.cpp" NO_RUN)
target_link_libraries(wavetable_storage_test PRIVATE slate_host_wave_storage slate_host_fat32)
slate_host_program(wavetable_residency_test "${SLATE_HOST_TESTS_DIR}/wavetable_residency.cpp" NO_RUN)
target_link_libraries(wavetable_residency_test PRIVATE slate_host_wave_storage slate_host_fat32)
slate_host_objects(slate_host_preset_storage
    "${SLATE_FIRMWARE}/application/preset_storage.cpp")
target_link_libraries(slate_host_preset_storage INTERFACE slate_host_preset_codec slate_host_wave_storage)
slate_host_program(fat32 "${SLATE_HOST_TESTS_DIR}/fat32.cpp")
target_link_libraries(fat32 PRIVATE slate_host_test_main)
target_link_libraries(fat32 PRIVATE slate_host_preset_storage slate_host_fat32
    slate_host_sequencer_runtime slate_host_shared_transport ${SLATE_CONTROL_HOST_LIBRARIES}
    slate_host_synthesis_kernel slate_host_shared_pitch slate_host_parameters)
slate_host_program(program_bank_reader "${SLATE_HOST_TESTS_DIR}/program_bank_reader.cpp" NO_RUN)
target_link_libraries(program_bank_reader PRIVATE slate_host_preset_storage slate_host_fat32
    slate_host_sequencer_runtime slate_host_shared_transport ${SLATE_CONTROL_HOST_LIBRARIES}
    slate_host_synthesis_kernel slate_host_shared_pitch slate_host_parameters)
slate_host_program(usb_drive "${SLATE_HOST_TESTS_DIR}/usb_drive.cpp"
    "${SLATE_FIRMWARE}/bootloader/usb_drive.cpp"
    "${SLATE_FIRMWARE}/platform/usb_control.c" "${SLATE_FIRMWARE}/platform/usb_descriptors.c")
target_link_libraries(usb_drive PRIVATE slate_host_test_main)
target_compile_definitions(usb_drive PRIVATE SLATE_USB_STORAGE_DEVICE=1)
target_compile_options(usb_drive PRIVATE "-include" "${SLATE_HOST_TESTS_DIR}/platform_registers.h")
target_include_directories(usb_drive PRIVATE "${SLATE_FIRMWARE}/bootloader")
slate_host_program(usb_drive_bulk "${SLATE_HOST_TESTS_DIR}/usb_drive_bulk.cpp"
    "${SLATE_FIRMWARE}/platform/usb_bulk.c")
target_link_libraries(usb_drive_bulk PRIVATE slate_host_test_main)
target_compile_definitions(usb_drive_bulk PRIVATE SLATE_USB_STORAGE_DEVICE=1)
target_compile_options(usb_drive_bulk PRIVATE "-include" "${SLATE_HOST_TESTS_DIR}/platform_registers.h")
slate_host_objects(slate_host_usb_msc "${SLATE_FIRMWARE}/common/usb_msc.cpp")
slate_host_program(usb_msc "${SLATE_HOST_TESTS_DIR}/usb_msc.cpp")
target_link_libraries(usb_msc PRIVATE slate_host_test_main)
target_link_libraries(usb_msc PRIVATE slate_host_usb_msc)
slate_host_program(usb_drive_msc "${SLATE_HOST_TESTS_DIR}/usb_msc.cpp" "${SLATE_FIRMWARE}/common/usb_msc.cpp")
target_link_libraries(usb_drive_msc PRIVATE slate_host_test_main)
target_compile_definitions(usb_drive_msc PRIVATE SLATE_USB_STORAGE_DEVICE=1)

slate_host_program(image_admission "${SLATE_HOST_TESTS_DIR}/image_admission.cpp" NO_RUN)
target_link_libraries(image_admission PRIVATE slate_host_image_admission)

slate_host_program(wavetable_assets_test "${SLATE_HOST_TESTS_DIR}/wavetable_assets.cpp" NO_RUN)
target_link_libraries(wavetable_assets_test PRIVATE slate_host_wavetable_assets)
slate_host_program(wavetable_source_test "${SLATE_HOST_TESTS_DIR}/wavetable_source.cpp" NO_RUN)
target_link_libraries(wavetable_source_test PRIVATE slate_host_wavetable_source slate_host_wavetable_assets slate_host_test_main)
slate_host_program(wavetable_source_portable_test "${SLATE_HOST_TESTS_DIR}/wavetable_source.cpp" NO_RUN)
target_link_libraries(wavetable_source_portable_test PRIVATE
    slate_host_wavetable_source_portable slate_host_wavetable_assets slate_host_test_main)
slate_host_program(wavetable_rows_test "${SLATE_HOST_TESTS_DIR}/wavetable_rows.cpp" NO_RUN)
target_link_libraries(wavetable_rows_test PRIVATE slate_host_wavetable_source slate_host_wavetable_assets slate_host_test_main)
slate_host_program(wavetable_flash_access_test "${SLATE_HOST_TESTS_DIR}/wavetable_flash_access.cpp" NO_RUN)
target_link_libraries(wavetable_flash_access_test PRIVATE slate_host_wavetable_source slate_host_wavetable_assets slate_host_test_main)
slate_host_program(wavetable_fm_analysis "${SLATE_HOST_TESTS_DIR}/wavetable_fm_analysis.cpp" NO_RUN)
target_link_libraries(wavetable_fm_analysis PRIVATE slate_host_wavetable_source slate_host_wavetable_assets)

set(SLATE_USB_REGISTER_SEAM "${SLATE_HOST_TESTS_DIR}/platform_registers.h")
slate_host_objects(slate_host_usb_control_components
    "${SLATE_FIRMWARE}/platform/usb_descriptors.c"
    "${SLATE_FIRMWARE}/platform/usb_control.c")
target_compile_options(slate_host_usb_control_components PRIVATE "-include" "${SLATE_USB_REGISTER_SEAM}")
slate_host_objects(slate_host_usb_device_components
    "${SLATE_FIRMWARE}/platform/usb_device.c"
    "${SLATE_FIRMWARE}/platform/usb_ep0.c"
    "${SLATE_FIRMWARE}/platform/usb_bulk.c"
    "${SLATE_FIRMWARE}/platform/usb_audio_endpoint.c"
    "${SLATE_FIRMWARE}/platform/midi_capture.c")
target_compile_options(slate_host_usb_device_components PRIVATE "-include" "${SLATE_USB_REGISTER_SEAM}")
slate_host_objects(slate_host_usb_host_component "${SLATE_FIRMWARE}/platform/usb_host_port.c")
target_compile_options(slate_host_usb_host_component PRIVATE "-include" "${SLATE_USB_REGISTER_SEAM}")
slate_host_program(usb_control "${SLATE_HOST_TESTS_DIR}/usb_control.cpp" NO_RUN)
target_link_libraries(usb_control PRIVATE slate_host_test_main)
target_link_libraries(usb_control PRIVATE slate_host_usb_control_components)
slate_host_program(usb_device "${SLATE_HOST_TESTS_DIR}/usb_device.cpp"
    "${SLATE_FIRMWARE}/application/midi_service.cpp"
    "${SLATE_FIRMWARE}/application/usb_audio_stream.cpp" NO_RUN)
target_link_libraries(usb_device PRIVATE slate_host_usb_control_components slate_host_usb_device_components slate_host_test_main)
slate_host_program(usb_host_port "${SLATE_HOST_TESTS_DIR}/usb_host_port.cpp" NO_RUN)
target_link_libraries(usb_host_port PRIVATE slate_host_usb_host_component slate_host_test_main)
slate_host_program(usb_drive_host_port "${SLATE_HOST_TESTS_DIR}/usb_host_port.cpp"
    "${SLATE_FIRMWARE}/platform/usb_host_port.c")
target_compile_definitions(usb_drive_host_port PRIVATE SLATE_USB_STORAGE_DEVICE=1)
target_link_libraries(usb_drive_host_port PRIVATE slate_host_test_main)
target_compile_options(usb_drive_host_port PRIVATE "-include" "${SLATE_USB_REGISTER_SEAM}")

slate_host_program(stack_usage_test "${SLATE_HOST_TESTS_DIR}/stack_usage_test.cpp"
    "${SLATE_FIRMWARE}/platform/stack_usage.c" NO_RUN)
target_link_libraries(stack_usage_test PRIVATE slate_host_test_main)

slate_host_objects(slate_host_application_status
    "${SLATE_FIRMWARE}/application/status.cpp"
    "${SLATE_FIRMWARE}/application/status_sampler.cpp")
slate_host_objects(slate_host_application_status_timing
    "${SLATE_FIRMWARE}/application/status.cpp"
    "${SLATE_FIRMWARE}/application/status_sampler.cpp")
target_compile_definitions(slate_host_application_status_timing PRIVATE SLATE_TIMING=1)
slate_host_objects(slate_host_diagnostic_snapshot "${SLATE_FIRMWARE}/application/diagnostic_snapshot.cpp")
target_compile_definitions(slate_host_diagnostic_snapshot PRIVATE SLATE_TIMING=1)
slate_host_program(application_status_normal "${SLATE_HOST_TESTS_DIR}/application_status_test.cpp" NO_RUN)
target_link_libraries(application_status_normal PRIVATE slate_host_application_status slate_host_test_main)
slate_host_program(application_status_timing "${SLATE_HOST_TESTS_DIR}/application_status_test.cpp" NO_RUN)
target_compile_definitions(application_status_timing PRIVATE SLATE_TIMING=1)
target_link_libraries(application_status_timing PRIVATE slate_host_application_status_timing slate_host_diagnostic_snapshot
    slate_host_timing slate_host_test_main)

slate_host_objects(application_format_c "${SLATE_HOST_TESTS_DIR}/application_format.c")
slate_host_objects(application_format_cpp "${SLATE_HOST_TESTS_DIR}/application_format.cpp")

slate_host_objects(slate_host_boot_control
    "${SLATE_FIRMWARE}/boot/control.cpp"
    "${SLATE_FIRMWARE}/boot/maintenance_display.cpp"
    "${SLATE_FIRMWARE}/boot/panel_input.cpp")
slate_host_objects(slate_host_boot_reset_contract "${SLATE_FIRMWARE}/boot/reset_contract.cpp")
slate_host_program(boot_reset "${CMAKE_CURRENT_BINARY_DIR}/boot_reset_test.cpp" NO_RUN)
target_link_libraries(boot_reset PRIVATE slate_host_boot_reset_contract)
slate_host_objects(slate_host_boot_firmware
    "${SLATE_FIRMWARE}/bootloader/maintenance_files.cpp"
    "${SLATE_FIRMWARE}/bootloader/maintenance_install.cpp"
    "${SLATE_FIRMWARE}/application/fat32_volume.cpp")
slate_host_program(boot_control "${CMAKE_CURRENT_BINARY_DIR}/boot_control_test.cpp" NO_RUN)
target_link_libraries(boot_control PRIVATE slate_host_boot_control slate_host_image_admission slate_host_sha256)
slate_host_program(boot_firmware "${CMAKE_CURRENT_BINARY_DIR}/boot_firmware_test.cpp" NO_RUN)
target_link_libraries(boot_firmware PRIVATE slate_host_boot_firmware slate_host_image_admission
    slate_host_sha256)

set(SLATE_BOOT_REGISTER_SEAM "${SLATE_HOST_CHECK_TEMPLATES}/boot_register_test.h.in")
slate_host_objects(slate_host_boot_maintenance_flash
    "${SLATE_FIRMWARE}/platform/flash_program.c"
    "${SLATE_FIRMWARE}/platform/application_flash.c")
target_compile_options(slate_host_boot_maintenance_flash PRIVATE "-include" "${SLATE_BOOT_REGISTER_SEAM}")
slate_host_program(boot_flash "${CMAKE_CURRENT_BINARY_DIR}/boot_flash_test.cpp" NO_RUN)
target_link_libraries(boot_flash PRIVATE slate_host_boot_maintenance_flash)
slate_host_objects(slate_host_boot_reset_capture "${SLATE_FIRMWARE}/platform/reset_capture.c")
target_compile_options(slate_host_boot_reset_capture PRIVATE "-include" "${SLATE_BOOT_REGISTER_SEAM}")
slate_host_program(boot_reset_capture "${CMAKE_CURRENT_BINARY_DIR}/boot_reset_capture_test.cpp" NO_RUN)
target_link_libraries(boot_reset_capture PRIVATE slate_host_boot_reset_capture slate_host_boot_reset_contract)
slate_host_objects(slate_host_boot_platform_registers
    "${SLATE_FIRMWARE}/platform/clock.c"
    "${SLATE_FIRMWARE}/platform/panel.c"
    "${SLATE_FIRMWARE}/platform/display.c"
    "${SLATE_FIRMWARE}/platform/transfer_cleanup.c")
target_compile_options(slate_host_boot_platform_registers PRIVATE "-include" "${SLATE_BOOT_REGISTER_SEAM}")
slate_host_program(boot_platform "${CMAKE_CURRENT_BINARY_DIR}/boot_platform_test.cpp" NO_RUN)
target_link_libraries(boot_platform PRIVATE slate_host_boot_platform_registers slate_host_boot_control
    slate_host_image_admission slate_host_sha256)

slate_host_program(section_memory "${SLATE_HOST_TESTS_DIR}/section_memory.c")
target_sources(section_memory PRIVATE "${SLATE_FIRMWARE}/platform/section_memory.c")
target_compile_options(section_memory PRIVATE -ffreestanding -fno-builtin)

add_custom_target(slate_host_fixture_tests DEPENDS
    image_admission usb_control usb_device usb_host_port stack_usage_test
    application_status_normal application_status_timing application_format_c application_format_cpp
    boot_reset boot_control boot_firmware boot_flash boot_reset_capture boot_platform section_memory)

add_custom_target(slate_host_asset_tests DEPENDS
    wavetable_assets_test wavetable_source_test wavetable_source_portable_test wavetable_rows_test
    wavetable_flash_access_test)

slate_host_objects(slate_host_midi_transmit
    "${SLATE_FIRMWARE}/application/midi_transmit.cpp")
slate_host_program(midi_transmit "${SLATE_HOST_TESTS_DIR}/midi_transmit.cpp")
target_link_libraries(midi_transmit PRIVATE slate_host_test_main)
target_compile_definitions(midi_transmit PRIVATE SLATE_MIDI_CAPTURE_TESTING=1)
target_link_libraries(midi_transmit PRIVATE slate_host_midi_transmit slate_host_midi_service slate_host_midi_capture)
slate_host_objects(slate_host_public_midi
    "${SLATE_FIRMWARE}/application/public_midi.cpp")
slate_host_objects(slate_host_application_runtime
    "${SLATE_FIRMWARE}/application/application_runtime.cpp"
    "${SLATE_FIRMWARE}/application/application_presets.cpp"
    "${SLATE_FIRMWARE}/application/preset_lifecycle.cpp"
    "${SLATE_FIRMWARE}/application/preset_lifecycle_patterns.cpp"
    "${SLATE_FIRMWARE}/application/preset_morph.cpp"
    "${SLATE_FIRMWARE}/application/program_randomizer.cpp"
    "${SLATE_FIRMWARE}/application/application_banks.cpp"
    "${SLATE_FIRMWARE}/application/wave_bank_work.cpp"
    "${SLATE_FIRMWARE}/application/midi_recall.cpp"
    "${SLATE_FIRMWARE}/application/public_catalog.cpp"
    "${SLATE_FIRMWARE}/application/public_editor.cpp"
    "${SLATE_FIRMWARE}/application/public_sysex_service.cpp"
    "${SLATE_FIRMWARE}/application/application_sysex.cpp"
    "${SLATE_FIRMWARE}/application/storage_fixture.cpp"
    "${SLATE_FIRMWARE}/application/public_library.cpp"
    "${SLATE_FIRMWARE}/application/public_object_transfer.cpp"
    "${SLATE_FIRMWARE}/application/preset_operation.cpp"
    "${SLATE_FIRMWARE}/application/storage_arbiter.cpp"
    "${SLATE_FIRMWARE}/application/curve_graph.cpp"
    "${SLATE_FIRMWARE}/application/display_service.cpp"
    "${SLATE_FIRMWARE}/application/panel_service.cpp"
    "${SLATE_FIRMWARE}/application/sound_panel.cpp")
file(GLOB SLATE_APPLICATION_RUNTIME_TESTS CONFIGURE_DEPENDS "${SLATE_HOST_TESTS_DIR}/application_runtime/*.cpp")
slate_host_program(application_runtime ${SLATE_APPLICATION_RUNTIME_TESTS})
target_link_libraries(application_runtime PRIVATE slate_host_test_main slate_host_application_status
    slate_host_audio_producer slate_host_audio_ring)
target_link_libraries(application_runtime PRIVATE
    slate_host_application_runtime slate_host_public_midi slate_host_midi_transmit slate_host_usb_msc slate_host_fat32 slate_host_preset_storage
    slate_host_midi_service slate_host_direct_midi_owner
    slate_host_block_handoff slate_host_synthesis_runtime
    ${SLATE_CONTROL_HOST_LIBRARIES} slate_host_synthesis_kernel slate_host_shared_pitch slate_host_parameters)

slate_host_objects(slate_host_application_runtime_timing
    "${SLATE_FIRMWARE}/application/application_runtime.cpp"
    "${SLATE_FIRMWARE}/application/application_presets.cpp"
    "${SLATE_FIRMWARE}/application/preset_lifecycle.cpp"
    "${SLATE_FIRMWARE}/application/preset_lifecycle_patterns.cpp"
    "${SLATE_FIRMWARE}/application/preset_morph.cpp"
    "${SLATE_FIRMWARE}/application/program_randomizer.cpp"
    "${SLATE_FIRMWARE}/application/application_banks.cpp"
    "${SLATE_FIRMWARE}/application/wave_bank_work.cpp"
    "${SLATE_FIRMWARE}/application/midi_recall.cpp"
    "${SLATE_FIRMWARE}/application/public_catalog.cpp"
    "${SLATE_FIRMWARE}/application/public_editor.cpp"
    "${SLATE_FIRMWARE}/application/public_sysex_service.cpp"
    "${SLATE_FIRMWARE}/application/application_sysex.cpp"
    "${SLATE_FIRMWARE}/application/storage_fixture.cpp"
    "${SLATE_FIRMWARE}/application/public_library.cpp"
    "${SLATE_FIRMWARE}/application/public_object_transfer.cpp"
    "${SLATE_FIRMWARE}/application/preset_operation.cpp"
    "${SLATE_FIRMWARE}/application/storage_arbiter.cpp"
    "${SLATE_FIRMWARE}/application/curve_graph.cpp"
    "${SLATE_FIRMWARE}/application/display_service.cpp"
    "${SLATE_FIRMWARE}/application/panel_service.cpp"
    "${SLATE_FIRMWARE}/application/sound_panel.cpp"
    "${SLATE_FIRMWARE}/platform/stack_usage.c")
target_compile_definitions(slate_host_application_runtime_timing PRIVATE SLATE_TIMING=1)
slate_host_program(application_runtime_timing ${SLATE_APPLICATION_RUNTIME_TESTS})
target_link_libraries(application_runtime_timing PRIVATE slate_host_test_main slate_host_application_status_timing
    slate_host_diagnostic_midi slate_host_diagnostic_snapshot slate_host_audio_producer_timing slate_host_audio_ring_timing)
target_compile_definitions(application_runtime_timing PRIVATE SLATE_TIMING=1)
target_link_libraries(application_runtime_timing PRIVATE
    slate_host_application_runtime_timing slate_host_public_midi slate_host_midi_transmit slate_host_usb_msc slate_host_fat32 slate_host_preset_storage
    slate_host_midi_service slate_host_timing
    slate_host_direct_midi_owner_timing slate_host_block_handoff_timing
    ${SLATE_CONTROL_TIMING_HOST_LIBRARIES} slate_host_synthesis_kernel slate_host_synthesis_runtime_timing
    slate_host_shared_pitch slate_host_parameters)

slate_host_library(slate_host_preset_morph
    "${SLATE_FIRMWARE}/application/preset_morph.cpp"
    "${SLATE_FIRMWARE}/application/program_randomizer.cpp"
    "${SLATE_FIRMWARE}/application/wave_bank_work.cpp"
    "${SLATE_FIRMWARE}/application/storage_arbiter.cpp"
    "${SLATE_FIRMWARE}/application/storage_fixture.cpp")
slate_host_program(preset_morph "${SLATE_HOST_TESTS_DIR}/preset_morph.cpp")
target_link_libraries(preset_morph PRIVATE slate_host_test_main)
target_link_libraries(preset_morph PRIVATE
    slate_host_preset_morph slate_host_preset_storage slate_host_usb_msc slate_host_fat32
    slate_host_midi_service slate_host_midi_capture slate_host_direct_midi_owner
    slate_host_block_handoff slate_host_synthesis_runtime
    ${SLATE_CONTROL_HOST_LIBRARIES} slate_host_synthesis_kernel slate_host_shared_pitch slate_host_parameters)

slate_host_program(audio "${SLATE_HOST_TESTS_DIR}/audio.cpp")
target_link_libraries(audio PRIVATE slate_host_test_main)
slate_host_program(binary32_integer "${SLATE_HOST_TESTS_DIR}/binary32_integer.cpp")
target_link_libraries(binary32_integer PRIVATE slate_host_test_main)
slate_host_program(byte_text "${SLATE_HOST_TESTS_DIR}/byte_text.cpp")
target_link_libraries(byte_text PRIVATE slate_host_test_main)
target_link_libraries(audio PRIVATE slate_host_audio_producer slate_host_audio_ring)
slate_host_program(audio_timing "${SLATE_HOST_TESTS_DIR}/audio.cpp")
target_link_libraries(audio_timing PRIVATE slate_host_test_main)
target_compile_definitions(audio_timing PRIVATE SLATE_TIMING=1)
target_link_libraries(audio_timing PRIVATE slate_host_audio_producer_timing slate_host_audio_ring_timing slate_host_timing)

slate_host_program(midi "${SLATE_HOST_TESTS_DIR}/midi.cpp")
target_link_libraries(midi PRIVATE slate_host_test_main)
target_compile_definitions(midi PRIVATE SLATE_MIDI_CAPTURE_TESTING=1)
target_link_libraries(midi PRIVATE slate_host_midi_service slate_host_midi_capture)
slate_host_program(midi_edit_dispatcher "${SLATE_HOST_TESTS_DIR}/midi_edit_dispatcher.cpp")
target_link_libraries(midi_edit_dispatcher PRIVATE slate_host_test_main)
target_link_libraries(midi_edit_dispatcher PRIVATE slate_host_midi_edit_dispatcher slate_host_parameters)

slate_host_objects(slate_host_runtime_memory
    "${SLATE_FIRMWARE}/runtime/memory.cpp")
target_compile_definitions(slate_host_runtime_memory PRIVATE
    memset=slate_runtime_memset memcpy=slate_runtime_memcpy)
slate_host_program(runtime_memory "${SLATE_HOST_TESTS_DIR}/runtime_memory.cpp")
target_link_libraries(runtime_memory PRIVATE slate_host_test_main)
target_link_libraries(runtime_memory PRIVATE slate_host_runtime_memory)

target_compile_definitions(slate_host_block_handoff_testing PRIVATE SLATE_BLOCK_HANDOFF_TESTING=1)
file(GLOB SLATE_BLOCK_HANDOFF_TESTS CONFIGURE_DEPENDS "${SLATE_HOST_TESTS_DIR}/block_handoff/*.cpp")
slate_host_program(block_handoff ${SLATE_BLOCK_HANDOFF_TESTS})
target_link_libraries(block_handoff PRIVATE slate_host_test_main)
target_compile_definitions(block_handoff PRIVATE SLATE_BLOCK_HANDOFF_TESTING=1 SLATE_MIDI_CAPTURE_TESTING=1)
target_link_libraries(block_handoff PRIVATE
    slate_host_midi_service slate_host_direct_midi_owner slate_host_block_handoff_testing
    slate_host_audio_producer ${SLATE_CONTROL_HOST_LIBRARIES} slate_host_synthesis_kernel slate_host_shared_pitch
    slate_host_parameters slate_host_midi_capture slate_host_audio_ring)

target_compile_definitions(slate_host_block_handoff_timing PRIVATE SLATE_TIMING=1)
slate_host_objects(slate_host_timing
    "${SLATE_FIRMWARE}/application/timing.cpp")
target_compile_definitions(slate_host_timing PRIVATE SLATE_TIMING=1)
slate_host_program(timing_profile "${SLATE_HOST_TESTS_DIR}/timing_profile.cpp")
target_link_libraries(timing_profile PRIVATE slate_host_test_main)
target_compile_definitions(timing_profile PRIVATE SLATE_TIMING=1)
target_link_libraries(timing_profile PRIVATE slate_host_timing)
slate_host_program(block_handoff_timing "${SLATE_HOST_TESTS_DIR}/block_handoff_timing.cpp")
target_link_libraries(block_handoff_timing PRIVATE slate_host_test_main)
target_compile_definitions(block_handoff_timing PRIVATE SLATE_TIMING=1 SLATE_BLOCK_HANDOFF_TESTING=1)
target_link_libraries(block_handoff_timing PRIVATE
    slate_host_midi_service slate_host_direct_midi_owner_timing
    slate_host_block_handoff_timing_testing slate_host_timing ${SLATE_CONTROL_TIMING_HOST_LIBRARIES} slate_host_synthesis_kernel
    slate_host_shared_pitch slate_host_parameters slate_host_midi_capture)

target_link_libraries(block_handoff_timing PRIVATE slate_host_audio_producer_timing slate_host_audio_ring)

slate_host_program(shared_pitch "${SLATE_HOST_TESTS_DIR}/shared_pitch.cpp")
target_link_libraries(shared_pitch PRIVATE slate_host_test_main)

foreach(profile normal timing)
    slate_host_program(sub_runtime_${profile} "${SLATE_HOST_TESTS_DIR}/sub_runtime.cpp")
target_link_libraries(sub_runtime_${profile} PRIVATE slate_host_test_main)
    target_link_libraries(sub_runtime_${profile} PRIVATE
        slate_host_synthesis_kernel slate_host_parameters slate_host_shared_pitch
        slate_host_midi_service slate_host_midi_capture slate_host_audio_ring)
    if(profile STREQUAL "timing")
        target_link_libraries(sub_runtime_${profile} PRIVATE slate_host_synthesis_runtime_timing)
        target_compile_definitions(sub_runtime_${profile} PRIVATE SLATE_TIMING=1)
        target_link_libraries(sub_runtime_${profile} PRIVATE ${SLATE_CONTROL_TIMING_HOST_LIBRARIES}
            slate_host_block_handoff_timing slate_host_audio_producer_timing
            slate_host_direct_midi_owner_timing slate_host_timing)
    else()
        target_link_libraries(sub_runtime_${profile} PRIVATE slate_host_synthesis_runtime)
        target_link_libraries(sub_runtime_${profile} PRIVATE ${SLATE_CONTROL_HOST_LIBRARIES}
            slate_host_block_handoff slate_host_audio_producer slate_host_direct_midi_owner)
    endif()
endforeach()
foreach(profile normal timing)
    slate_host_program(acid_runtime_${profile} "${SLATE_HOST_TESTS_DIR}/acid_runtime.cpp")
target_link_libraries(acid_runtime_${profile} PRIVATE slate_host_test_main)
    target_link_libraries(acid_runtime_${profile} PRIVATE
        slate_host_synthesis_kernel slate_host_shared_pitch slate_host_parameters)
    if(profile STREQUAL "timing")
        target_compile_definitions(acid_runtime_${profile} PRIVATE SLATE_TIMING=1)
        target_link_libraries(acid_runtime_${profile} PRIVATE ${SLATE_CONTROL_TIMING_HOST_LIBRARIES}
            slate_host_timing)
    else()
        target_link_libraries(acid_runtime_${profile} PRIVATE ${SLATE_CONTROL_HOST_LIBRARIES})
    endif()
endforeach()
target_link_libraries(shared_pitch PRIVATE slate_host_shared_pitch)
slate_host_program(acid_interpreter "${SLATE_HOST_TESTS_DIR}/acid_interpreter.cpp"
    "${SLATE_FIRMWARE}/application/acid_interpreter.cpp")
target_link_libraries(acid_interpreter PRIVATE slate_host_test_main)
target_link_libraries(acid_interpreter PRIVATE slate_host_shared_pitch slate_host_parameters)
slate_host_program(direct_midi_owner "${SLATE_HOST_TESTS_DIR}/direct_midi_owner.cpp")
target_link_libraries(direct_midi_owner PRIVATE slate_host_test_main)
target_link_libraries(direct_midi_owner PRIVATE
    slate_host_direct_midi_owner slate_host_shared_pitch slate_host_parameters)

slate_host_program(synthesis_kernel "${SLATE_HOST_TESTS_DIR}/synthesis_kernel.cpp")
target_link_libraries(synthesis_kernel PRIVATE slate_host_test_main)
target_compile_definitions(synthesis_kernel PRIVATE SLATE_TIMING=1)
target_link_libraries(synthesis_kernel PRIVATE
    ${SLATE_CONTROL_HOST_LIBRARIES} slate_host_synthesis_kernel slate_host_shared_pitch slate_host_parameters slate_host_timing)
slate_host_program(wavetable_adoption "${SLATE_HOST_TESTS_DIR}/wavetable_adoption.cpp")
target_link_libraries(wavetable_adoption PRIVATE slate_host_test_main)
target_link_libraries(wavetable_adoption PRIVATE
    ${SLATE_CONTROL_HOST_LIBRARIES} slate_host_synthesis_kernel slate_host_shared_pitch slate_host_parameters)
slate_host_program(control_publication "${SLATE_HOST_TESTS_DIR}/control_publication.cpp")
target_link_libraries(control_publication PRIVATE slate_host_test_main)
target_compile_definitions(control_publication PRIVATE SLATE_BLOCK_HANDOFF_TESTING=1 SLATE_ENVELOPE_TESTING=1 SLATE_TIMING=1)
set(SLATE_PUBLICATION_HOST_LIBRARIES ${SLATE_CONTROL_TIMING_HOST_LIBRARIES})
list(REMOVE_ITEM SLATE_PUBLICATION_HOST_LIBRARIES slate_host_envelope_timing)
target_link_libraries(control_publication PRIVATE ${SLATE_PUBLICATION_HOST_LIBRARIES} slate_host_envelope_testing slate_host_timing
    slate_host_synthesis_kernel slate_host_shared_pitch slate_host_parameters
    slate_host_audio_producer_timing slate_host_audio_ring_timing
    slate_host_block_handoff_testing slate_host_midi_service slate_host_direct_midi_owner slate_host_midi_capture)
target_link_options(control_publication PRIVATE "-Wl,--wrap=slate_parameter_to_physical")
slate_host_program(sub_pitch "${SLATE_HOST_TESTS_DIR}/sub_pitch.cpp"
    "${SLATE_HOST_TESTS_DIR}/sub_pitch_kernel.cpp")
target_link_libraries(sub_pitch PRIVATE slate_host_test_main)
target_link_libraries(sub_pitch PRIVATE
    ${SLATE_CONTROL_HOST_LIBRARIES} slate_host_synthesis_kernel slate_host_shared_pitch slate_host_parameters slate_host_direct_midi_owner)
slate_host_program(acid_pitch "${SLATE_HOST_TESTS_DIR}/acid_pitch.cpp")
target_link_libraries(acid_pitch PRIVATE slate_host_test_main)
target_link_libraries(acid_pitch PRIVATE
    ${SLATE_CONTROL_HOST_LIBRARIES} slate_host_synthesis_kernel slate_host_shared_pitch slate_host_parameters)
slate_host_program(oscillator_waveforms "${SLATE_HOST_TESTS_DIR}/oscillator_waveforms.cpp")
target_link_libraries(oscillator_waveforms PRIVATE slate_host_test_main)
slate_host_program(waveform_signals "${SLATE_HOST_TESTS_DIR}/waveform_signals.cpp" NO_RUN)
slate_host_program(kick_reference "${SLATE_HOST_TESTS_DIR}/kick_reference.cpp")
target_link_libraries(kick_reference PRIVATE slate_host_test_main)
slate_host_program(fm_source "${SLATE_HOST_TESTS_DIR}/fm_source.cpp")
target_link_libraries(fm_source PRIVATE slate_host_test_main)
target_link_libraries(fm_source PRIVATE slate_host_fm_source)
slate_host_program(sub_source "${SLATE_HOST_TESTS_DIR}/sub_source.cpp"
    "${SLATE_HOST_TESTS_DIR}/sub_source_kernel.cpp")
target_link_libraries(sub_source PRIVATE slate_host_test_main)
target_link_libraries(sub_source PRIVATE
    ${SLATE_CONTROL_HOST_LIBRARIES} slate_host_synthesis_kernel slate_host_shared_pitch slate_host_parameters)
slate_host_program(utility_filter "${SLATE_HOST_TESTS_DIR}/utility_filter.cpp")
target_link_libraries(utility_filter PRIVATE slate_host_test_main)
target_link_libraries(utility_filter PRIVATE
    ${SLATE_CONTROL_HOST_LIBRARIES} slate_host_synthesis_kernel slate_host_shared_pitch slate_host_parameters)
slate_host_program(synthesis_filter "${SLATE_HOST_TESTS_DIR}/synthesis_filter.cpp")
target_link_libraries(synthesis_filter PRIVATE slate_host_test_main)
target_link_libraries(synthesis_filter PRIVATE
    ${SLATE_CONTROL_HOST_LIBRARIES} slate_host_synthesis_kernel slate_host_shared_pitch slate_host_parameters)
slate_host_program(filter_loudness "${SLATE_HOST_TESTS_DIR}/filter_loudness.cpp")
target_link_libraries(filter_loudness PRIVATE slate_host_test_main)
target_link_libraries(filter_loudness PRIVATE
    ${SLATE_CONTROL_HOST_LIBRARIES} slate_host_synthesis_kernel slate_host_shared_pitch slate_host_parameters)
slate_host_program(envelopes "${SLATE_HOST_TESTS_DIR}/envelopes.cpp")
target_link_libraries(envelopes PRIVATE slate_host_test_main)
target_link_libraries(envelopes PRIVATE
    ${SLATE_CONTROL_HOST_LIBRARIES} slate_host_synthesis_kernel slate_host_shared_pitch slate_host_parameters)
slate_host_program(curve_graph
    "${SLATE_HOST_TESTS_DIR}/curve_graph.cpp"
    "${SLATE_FIRMWARE}/application/curve_graph.cpp")
target_link_libraries(curve_graph PRIVATE slate_host_test_main)
slate_host_program(storage_arbiter
    "${SLATE_HOST_TESTS_DIR}/storage_arbiter.cpp"
    "${SLATE_FIRMWARE}/application/storage_arbiter.cpp")
target_link_libraries(storage_arbiter PRIVATE slate_host_test_main)
slate_host_program(modulation_sources
    "${SLATE_HOST_TESTS_DIR}/modulation_sources.cpp"
    "${SLATE_FIRMWARE}/core/modulation_sources.cpp")
target_link_libraries(modulation_sources PRIVATE slate_host_test_main)
target_link_libraries(modulation_sources PRIVATE
    slate_host_envelope slate_host_parameters)
foreach(name output_continuity output_safety)
    slate_host_program(${name} "${SLATE_HOST_TESTS_DIR}/${name}.cpp")
    target_link_libraries(${name} PRIVATE slate_host_test_main)
endforeach()

slate_host_objects(slate_host_diagnostic_midi
    "${SLATE_FIRMWARE}/application/diagnostic_profile.cpp"
    "${SLATE_FIRMWARE}/application/diagnostic_midi.cpp")
target_compile_definitions(slate_host_diagnostic_midi PRIVATE SLATE_TIMING=1)
slate_host_program(diagnostic_midi "${SLATE_HOST_TESTS_DIR}/diagnostic_midi.cpp" NO_RUN)
target_compile_definitions(diagnostic_midi PRIVATE SLATE_TIMING=1)
target_link_libraries(diagnostic_midi PRIVATE
    slate_host_diagnostic_midi slate_host_diagnostic_snapshot slate_host_midi_transmit slate_host_midi_service slate_host_midi_capture slate_host_timing slate_host_audio_ring_timing)
target_link_libraries(diagnostic_midi PRIVATE slate_host_test_main)
slate_host_objects(diagnostic_metadata_test "${SLATE_HOST_TESTS_DIR}/diagnostic_metadata.cpp")
set(SLATE_DIAGNOSTIC_DEFINITION_SOURCE "${CMAKE_CURRENT_BINARY_DIR}/diagnostic_definition_bindings.cpp")
set_source_files_properties("${SLATE_DIAGNOSTIC_DEFINITION_SOURCE}" PROPERTIES GENERATED TRUE)
slate_host_program(diagnostic_definition "${SLATE_DIAGNOSTIC_DEFINITION_SOURCE}" NO_RUN)
target_compile_definitions(diagnostic_definition PRIVATE SLATE_TIMING=1)
target_link_libraries(diagnostic_definition PRIVATE slate_host_diagnostic_snapshot)

slate_host_objects(slate_host_platform
    "${SLATE_FIRMWARE}/platform/audio.c"
    "${SLATE_FIRMWARE}/platform/cycles.c"
    "${SLATE_FIRMWARE}/platform/display.c"
    "${SLATE_FIRMWARE}/platform/panel.c"
    "${SLATE_FIRMWARE}/platform/din.c")
target_compile_definitions(slate_host_platform PRIVATE SLATE_TIMING=1)
target_compile_options(slate_host_platform PRIVATE
    "-include" "${SLATE_HOST_TESTS_DIR}/platform_registers.h")
slate_host_objects(slate_host_peripheral_services
    "${SLATE_FIRMWARE}/application/display_service.cpp"
    "${SLATE_FIRMWARE}/application/panel_service.cpp")
target_compile_definitions(slate_host_peripheral_services PRIVATE SLATE_TIMING=1)
slate_host_program(peripherals "${SLATE_HOST_TESTS_DIR}/peripherals.cpp")
target_link_libraries(peripherals PRIVATE slate_host_test_main)
target_compile_definitions(peripherals PRIVATE SLATE_TIMING=1)
target_link_libraries(peripherals PRIVATE
    slate_host_audio_producer_timing slate_host_peripheral_services slate_host_timing
    slate_host_midi_service slate_host_audio_ring_interleaved
    slate_host_midi_capture slate_host_platform)

get_property(SLATE_HOST_RUN_TARGETS GLOBAL PROPERTY SLATE_HOST_RUN_TARGETS)
add_custom_target(slate_host_tests DEPENDS diagnostic_midi preset_host program_bank_reader slate_host_fixture_tests ${SLATE_HOST_RUN_TARGETS})

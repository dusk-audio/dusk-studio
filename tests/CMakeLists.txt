include(FetchContent)

FetchContent_Declare(
    Catch2
    GIT_REPOSITORY https://github.com/catchorg/Catch2.git
    GIT_TAG        v3.5.4
    GIT_SHALLOW    TRUE)
FetchContent_MakeAvailable(Catch2)

FetchContent_GetProperties(Catch2)
if(catch2_POPULATED AND IS_DIRECTORY "${catch2_SOURCE_DIR}")
    get_property(testSubdirectories DIRECTORY PROPERTY SUBDIRECTORIES)
    list(FIND testSubdirectories "${catch2_SOURCE_DIR}" catch2DirectoryIndex)
    if(NOT catch2DirectoryIndex EQUAL -1)
        set_property(DIRECTORY "${catch2_SOURCE_DIR}" PROPERTY EXCLUDE_FROM_ALL TRUE)
    endif()
endif()

add_executable(dusk-studio-tests
    main.cpp
    # Shared native-host foundation (PortLayout / PortBuffers / INativeInstance)
    # is header-only + platform-neutral, so it links in the base target.
    hosting_port_layout.cpp
    hosting_insert_adapter.cpp
    ${CMAKE_SOURCE_DIR}/src/engine/hosting/InsertAdapter.cpp
    # Built-in insert rung: registry, the Utility unit and the slot that
    # presents it to the mixer.
    builtin_insert_slot.cpp
    daf_unit_instance.cpp
    daf_editor_host.cpp
    pump_pacing.cpp
    embedded_child_latch.cpp
    ${CMAKE_SOURCE_DIR}/src/ui/imgui/DafEditorHost.cpp
    ${CMAKE_SOURCE_DIR}/src/ui/imgui/PanelCover.cpp
    ${CMAKE_SOURCE_DIR}/src/engine/builtin/BuiltinInstance.cpp
    ${CMAKE_SOURCE_DIR}/src/engine/builtin/BuiltinRegistry.cpp
    ${CMAKE_SOURCE_DIR}/src/engine/builtin/DafUnitInstance.cpp
    ${CMAKE_SOURCE_DIR}/src/engine/builtin/UtilityUnit.cpp
    sfz_catalog.cpp
    sfz_library_scan.cpp
    sfz_transfer.cpp
    sfz_archive.cpp
    sfz_provider.cpp
    sfz_pack_store.cpp
    sfz_pack_index.cpp
    sfz_library_locations.cpp
    sfz_library_service.cpp
    sfz_artwork_cache.cpp
    sfz_directory_lease.cpp
    ${CMAKE_SOURCE_DIR}/src/engine/sfz/SfzLibrary.cpp
    ${CMAKE_SOURCE_DIR}/src/engine/sfz/SfzCatalog.cpp
    ${CMAKE_SOURCE_DIR}/src/engine/sfz/SfzCatalogEnvelope.cpp
    ${CMAKE_SOURCE_DIR}/src/engine/sfz/SfzTransfer.cpp
    ${CMAKE_SOURCE_DIR}/src/engine/sfz/SfzDirectoryLease.cpp
    ${CMAKE_SOURCE_DIR}/src/engine/sfz/SfzArtworkCache.cpp
    ${CMAKE_SOURCE_DIR}/src/engine/sfz/SfzArchive.cpp
    ${CMAKE_SOURCE_DIR}/src/engine/sfz/SfzPathPolicy.cpp
    ${CMAKE_SOURCE_DIR}/src/engine/sfz/SfzProvider.cpp
    ${CMAKE_SOURCE_DIR}/src/engine/sfz/SfzPackStore.cpp
    ${CMAKE_SOURCE_DIR}/src/engine/sfz/SfzPackIntegrity.cpp
    ${CMAKE_SOURCE_DIR}/src/engine/sfz/SfzPackIndex.cpp
    ${CMAKE_SOURCE_DIR}/src/engine/sfz/SfzLibraryLocations.cpp
    ${CMAKE_SOURCE_DIR}/src/engine/sfz/SfzLibraryService.cpp
    # Native CLAP tests + sources are added conditionally below.
    plugin_descriptor.cpp
    ${CMAKE_SOURCE_DIR}/src/engine/PluginDescriptor.cpp
    plugin_manager_descriptor.cpp
    plugin_scan_watchdog.cpp
    plugin_slot_persistence.cpp
    plugin_slot_auto_bypass.cpp
    plugin_slot_lifecycle.cpp
    plugin_slot_live_latency.cpp
    plugin_state_manifest.cpp
    lv2_temp_folders.cpp
    ${CMAKE_SOURCE_DIR}/src/engine/JuceLv2TempFolders.cpp
    ${CMAKE_SOURCE_DIR}/src/engine/PluginManager.cpp
    ${CMAKE_SOURCE_DIR}/src/engine/ScanProcess.cpp
    ${CMAKE_SOURCE_DIR}/src/engine/PluginSlot.cpp
    native_plugin_cache.cpp
    ${CMAKE_SOURCE_DIR}/src/engine/NativePluginCache.cpp
    plugin_scan_protocol.cpp
    plugin_backing_check.cpp
    plugin_search_paths.cpp
    default_input_choice.cpp
    session_tick_conversion.cpp
    tempo_map_conversion.cpp
    piano_roll_edit.cpp
    ${CMAKE_SOURCE_DIR}/src/ui/PianoRollEdit.cpp
    midi_timeline_schedule.cpp
    hosting_midi_fit.cpp
    juce_compat_midi_fill.cpp
    output_pair_routing.cpp
    multiband_comp_presets.cpp
    midi_merge.cpp
    midi_channel_playback.cpp
    midi_capture_stream.cpp
    midi_merge_playback.cpp
    midi_audition.cpp
    support/AllocationObserver.cpp
    ${CMAKE_SOURCE_DIR}/src/engine/MidiCaptureStream.cpp
    atomic_park.cpp
    audio_worker_pool.cpp
    audio_worker_pool_inline_blocks.cpp
    audio_worker_pool_partial_dispatch.cpp
    rt_priority.cpp
    key_routing.cpp
    ${CMAKE_SOURCE_DIR}/src/engine/KeyRouting.cpp
    ${CMAKE_SOURCE_DIR}/src/engine/AudioWorkerPool.cpp
    ${CMAKE_SOURCE_DIR}/src/engine/RealtimeScheduling.cpp
    foundation_rt_wake_event.cpp
    ${CMAKE_SOURCE_DIR}/src/foundation/RtWakeEvent.cpp
    embedded_modal_close_safety.cpp
    native_editor_owner.cpp
    x11_anti_pattern_guard.cpp
    platform_window_activation.cpp
    ipc_mac_backend_contract.cpp
    ipc_midi_wire.cpp
    ipc_param_push_queue.cpp
    ipc_windows_backend_contract.cpp
    single_instance_windows_contract.cpp
    stderr_marker_contract.cpp
    clap_editor_lifecycle.cpp
    panic_probe_fixtures.cpp
    plugin_state_diagnostics.cpp
    channel_strip_insert_rest.cpp
    channel_strip_midi_gate.cpp
    channel_strip_will_run_chain.cpp
    channel_strip_hardware_insert_lanes.cpp
    channel_strip_idle_gains.cpp
    ${CMAKE_SOURCE_DIR}/src/dsp/ChannelStrip.cpp
    tape_return.cpp
    ${CMAKE_SOURCE_DIR}/src/dsp/TapeReturn.cpp
    comp_stage_align.cpp
    ${CMAKE_SOURCE_DIR}/src/dsp/CompStageAlign.cpp
    insert_mode_defaults.cpp
    ${CMAKE_SOURCE_DIR}/src/dsp/AuxLaneStrip.cpp
    shortcuts_reference.cpp
    snap_helpers.cpp
    fade_shapes.cpp
    crossfade.cpp
    clone_plugin_snapshot.cpp
    fade_curve_path.cpp
    wheel_scroll.cpp
    file_importer_audio.cpp
    hardware_insert.cpp
    base64_decode.cpp
    legacy_state_base64.cpp
    vst3_standard_host_state.cpp
    session_round_trip.cpp
    session_unreferenced_audio.cpp
    session_builtin_insert_roundtrip.cpp
    session_tape_migration.cpp
    session_freeze_roundtrip.cpp
    session_region_bounds.cpp
    session_takes.cpp
    session_field_accessors.cpp
    session_names_colours.cpp
    take_comp.cpp
    take_lane_layout.cpp
    region_trim.cpp
    ruler_density.cpp
    session_transport_bounds.cpp
    session_corrupted_recovery.cpp
    session_clamp_corrupt_values.cpp
    session_appendix_parameters.cpp
    session_comp_params.cpp
    session_comp_serialization.cpp
    session_comp_migration.cpp
    session_format_version.cpp
    session_write_atomic.cpp
    session_portable_paths.cpp
    session_track_shrink.cpp
    track_move_plan.cpp
    session_track_move.cpp
    device_fallback_message.cpp
    plugin_scan_message.cpp
    pipewire_default_device.cpp
    imgui_gl_loader_win32.cpp
    device_interfaces.cpp
    device_state_blob.cpp
    restart_pacer.cpp
    ${CMAKE_SOURCE_DIR}/src/engine/device/DeviceStateBlob.cpp
    # Native DeviceManager orchestrator (mock-backend suite). Compiled with
    # neither DUSKSTUDIO_HAS_PIPEWIRE nor DUSKSTUDIO_HAS_ALSA, so the owning
    # juce adapters compile out and the TU links JUCE-free; the mock suite
    # injects its own device types via setDeviceTypesForTest.
    device_manager_native.cpp
    ${CMAKE_SOURCE_DIR}/src/engine/device/DeviceManager.cpp
    graph_clock.cpp
    device_clock_choice.cpp
    device_leased_callback.cpp
    update_checker_version.cpp
    session_schema_migration.cpp
    dsp_components_test.cpp
    chord_analyzer.cpp
    ${CMAKE_SOURCE_DIR}/src/dsp/ChordAnalyzer.cpp
    pitch_detector.cpp
    recording_byte_accuracy.cpp
    midi_fifo_overflow.cpp
    midi_device_layer.cpp
    core_midi_protocol.cpp
    ${CMAKE_SOURCE_DIR}/src/engine/midi/MidiDevices.cpp
    winmm_midi_protocol.cpp
    midi_time_code_decode.cpp
    midi_time_code_emit.cpp
    midi_clock_drift.cpp
    midi_sync_receiver.cpp
    ${CMAKE_SOURCE_DIR}/src/engine/MidiClockEmitter.cpp
    smpte_wrap.cpp
    automation_thinning.cpp
    automation_lane_edit.cpp
    ${CMAKE_SOURCE_DIR}/src/session/AutomationLaneEdit.cpp
    automation_lane_snapshot.cpp
    atomic_snapshot_reclaim.cpp
    pdc_math.cpp
    session_midi_tempolock_roundtrip.cpp
    session_apply_tempo_change.cpp
    session_fader_group.cpp
    transport_state_machine.cpp
    transport_stop_locate.cpp
    timeline_follow.cpp
    timeline_sample_rate.cpp
    aux_send_text.cpp
    largest_uniform_rect.cpp
    dsp_readout_severity.cpp
    loop_timeline.cpp
    capture_schedule.cpp
    own_take_window.cpp
    generated_midi_budget.cpp
    midi_bindings_preset.cpp
    midi_button_edges.cpp
    session_mcu_roundtrip.cpp
    console_bank_mapping.cpp
    console_comp_face_palette.cpp
    console_model.cpp
    console_strip_layout.cpp
    mastering_page_model.cpp
    console_value_text.cpp
    console_semantics.cpp
    console_menu_model.cpp
    console_editors.cpp
    console_panel_dialog.cpp
    console_automation_capture.cpp
    console_strip_actions.cpp
    track_meter_source.cpp
    repaint_gate.cpp
    level_meter_draw.cpp
    mcu_receiver_decode.cpp
    mcu_controller_emit.cpp
    mcu_fader_taper.cpp
    comp_mode_fanout.cpp
    foundation_message_thread.cpp
    foundation_timer_schedule.cpp
    foundation_thread_name.cpp
    foundation_undo_manager.cpp
    foundation_undo_manager_parity.cpp
    ${CMAKE_SOURCE_DIR}/src/engine/McuReceiver.cpp
    ${CMAKE_SOURCE_DIR}/src/engine/McuController.cpp
    ${CMAKE_SOURCE_DIR}/src/foundation/FolderRoute.cpp
    ${CMAKE_SOURCE_DIR}/src/foundation/MessageThread.cpp
    ${CMAKE_SOURCE_DIR}/src/foundation/ThreadName.cpp
    ${CMAKE_SOURCE_DIR}/src/foundation/UndoManager.cpp
    multisample_state_roundtrip.cpp
    multisample_hdcc_coalescing.cpp
    multisample_native_slot.cpp
    bounce_stem_filename.cpp
    bounce_stem_targets.cpp
    dp_importer_parse.cpp
    dp_aligner_align.cpp
    metronome_click.cpp
    ${CMAKE_SOURCE_DIR}/src/dsp/Metronome.cpp
    plugin_host_command_line.cpp
    sf2_reader_parse.cpp
    sf2_to_sfz_convert.cpp
    sf2_preset_sort.cpp
    ${CMAKE_SOURCE_DIR}/src/engine/multisample/DuskMultisampleProcessor.cpp
    ${CMAKE_SOURCE_DIR}/src/engine/multisample/Sf2Reader.cpp
    ${CMAKE_SOURCE_DIR}/src/engine/multisample/Sf2ToSfz.cpp
    ${CMAKE_SOURCE_DIR}/src/dsp/HardwareInsertSlot.cpp
    file_importer_midi.cpp
    ${CMAKE_SOURCE_DIR}/src/engine/FileImporter.cpp
    midi_file_reader.cpp
    ${CMAKE_SOURCE_DIR}/src/engine/midi/MidiFileReader.cpp
    midi_file_writer.cpp
    ${CMAKE_SOURCE_DIR}/src/engine/midi/MidiFileWriter.cpp
    midi_recovery.cpp
    ${CMAKE_SOURCE_DIR}/src/session/MidiRecovery.cpp
    midi_recovery_writer.cpp
    ${CMAKE_SOURCE_DIR}/src/session/MidiRecoveryWriter.cpp
    session_backups.cpp
    saved_lv2_states.cpp
    ${CMAKE_SOURCE_DIR}/src/session/SessionBackups.cpp
    ${CMAKE_SOURCE_DIR}/src/session/SavedLv2States.cpp
    ${CMAKE_SOURCE_DIR}/src/engine/BounceTargets.cpp
    render_destination.cpp
    ${CMAKE_SOURCE_DIR}/src/engine/RenderDestination.cpp
    session_open_alerts.cpp
    ${CMAKE_SOURCE_DIR}/src/engine/DpImporter.cpp
    ${CMAKE_SOURCE_DIR}/src/engine/DpAligner.cpp
    ${CMAKE_SOURCE_DIR}/src/engine/RecordManager.cpp
    ${CMAKE_SOURCE_DIR}/src/engine/MidiReplace.cpp
    midi_replace.cpp
    record_loop_take_stacking.cpp
    record_midi_merge_capture.cpp
    record_midi_overdub_diff.cpp
    record_midi_take_files.cpp
    record_offset_placement.cpp
    record_print_provenance.cpp
    record_stop_waits_for_audio.cpp
    playback_loop_read.cpp
    playback_read_capture.cpp
    playback_take_audition.cpp
    playback_live_swap.cpp
    playback_tape_routes.cpp
    playback_rolling_seek_threads.cpp
    ${CMAKE_SOURCE_DIR}/src/engine/PlaybackEngine.cpp
    mastering_player_resample.cpp
    mastering_player_file_release.cpp
    ${CMAKE_SOURCE_DIR}/src/engine/MasteringPlayer.cpp
    session_missing_sections.cpp
    session_key_source.cpp
    strip_settings.cpp
    session_save_as_consolidation.cpp
    session_automation_load_publish.cpp
    session_notepad_sidecar.cpp
    notepad_document.cpp
    notepad_editor_core.cpp
    notepad_source_view.cpp
    notepad_chords.cpp
    notepad_theme.cpp
    notepad_graphics_compatibility.cpp
    notepad_first_frame_probe.cpp
    appconfig_store.cpp
    filebrowser_choice.cpp
    ${CMAKE_SOURCE_DIR}/src/ui/FileBrowserChoice.cpp
    ${CMAKE_SOURCE_DIR}/src/ui/console/ConsoleController.cpp
    ${CMAKE_SOURCE_DIR}/src/ui/console/ConsoleModel.cpp
    ${CMAKE_SOURCE_DIR}/src/ui/console/StripLayout.cpp
    ${CMAKE_SOURCE_DIR}/src/ui/mastering/MasteringPageModel.cpp
    ${CMAKE_SOURCE_DIR}/src/ui/console/ConsoleParameters.cpp
    ${CMAKE_SOURCE_DIR}/src/ui/console/ConsoleSemantics.cpp
    ${CMAKE_SOURCE_DIR}/src/ui/console/ValueText.cpp
    ${CMAKE_SOURCE_DIR}/src/ui/console/ConsoleMenus.cpp
    ${CMAKE_SOURCE_DIR}/src/ui/console/ConsoleEditors.cpp
    ${CMAKE_SOURCE_DIR}/src/ui/console/StripActions.cpp
    console_tooltips.cpp
    ${CMAKE_SOURCE_DIR}/src/ui/console/ConsoleTooltips.cpp
    aux_lane_model.cpp
    ${CMAKE_SOURCE_DIR}/src/ui/console/AuxLaneModel.cpp
    console_accessibility.cpp
    ${CMAKE_SOURCE_DIR}/src/ui/console/ConsoleAccessibility.cpp
    io_config_model.cpp
    ${CMAKE_SOURCE_DIR}/src/ui/IoConfigModel.cpp
    hardware_insert_model.cpp
    ${CMAKE_SOURCE_DIR}/src/ui/HardwareInsertModel.cpp
    freeze_model.cpp
    ${CMAKE_SOURCE_DIR}/src/ui/FreezeModel.cpp
    plugin_picker_model.cpp
    ${CMAKE_SOURCE_DIR}/src/ui/PluginPickerModel.cpp
    ${CMAKE_SOURCE_DIR}/src/session/AutomationRecorder.cpp
    save_target_checks.cpp
    dropped_files_filter.cpp
    ${CMAKE_SOURCE_DIR}/src/ui/AppConfig.cpp
    ${CMAKE_SOURCE_DIR}/src/ui/NotepadDocument.cpp
    ${CMAKE_SOURCE_DIR}/src/ui/NotepadEditorCore.cpp
    ${CMAKE_SOURCE_DIR}/src/ui/NotepadChords.cpp
    ${CMAKE_SOURCE_DIR}/src/engine/MidiTimeCodeReceiver.cpp
    ${CMAKE_SOURCE_DIR}/src/engine/MidiTimeCodeEmitter.cpp
    session_arm_input_gate.cpp
    ${CMAKE_SOURCE_DIR}/src/session/CompMigration.cpp
    ${CMAKE_SOURCE_DIR}/src/session/CompParams.cpp
    ${CMAKE_SOURCE_DIR}/src/session/Session.cpp
    ${CMAKE_SOURCE_DIR}/src/session/StripSettings.cpp
    ${CMAKE_SOURCE_DIR}/src/session/SessionSerializer.cpp
    ${CMAKE_SOURCE_DIR}/src/engine/MidiSyncReceiver.cpp
    ${CMAKE_SOURCE_DIR}/src/session/MidiBindingsPreset.cpp
    ${CMAKE_SOURCE_DIR}/src/session/MidiLearnMenu.cpp
    ${CMAKE_SOURCE_DIR}/src/session/UnreferencedAudio.cpp
    ${CMAKE_SOURCE_DIR}/src/session/TakeComp.cpp
    region_join.cpp
    ${CMAKE_SOURCE_DIR}/src/session/RegionJoin.cpp
    session_templates.cpp
    ${CMAKE_SOURCE_DIR}/src/session/SessionTemplates.cpp)

target_include_directories(dusk-studio-tests PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/external/projucer-shim
    ${CMAKE_SOURCE_DIR}/external/clap/include)
target_include_directories(dusk-studio-tests SYSTEM PRIVATE ${CMAKE_SOURCE_DIR}/external/json)

if(WIN32)
    # shell32: CommandLineToArgvW plus SHGetKnownFolderPath; ole32:
    # CoTaskMemFree for the returned known-folder path; advapi32: per-user
    # security descriptors and token checks for the single-instance pipe;
    # bcrypt: BCryptGenRandom in the IPC channel backend compiled in below.
    target_sources(dusk-studio-tests PRIVATE ${CMAKE_SOURCE_DIR}/src/engine/midi/WinMmDeviceQuery.cpp)
    target_link_libraries(dusk-studio-tests PRIVATE shell32 ole32 advapi32 bcrypt winmm)
endif()

# pffft backend for dusk::audio::Fft, plus its A/B parity suite. The pffft
# object library (include dir + warning silencing) is defined in the root
# CMakeLists and shared with the app target.
target_sources(dusk-studio-tests PRIVATE
    fft_pffft_parity.cpp
    phase_analyzer.cpp
    ${CMAKE_SOURCE_DIR}/src/dsp/PhaseAnalyzer.cpp
    ${CMAKE_SOURCE_DIR}/src/foundation/Fft.cpp)
target_link_libraries(dusk-studio-tests PRIVATE dusk-pffft)

# Display order for right-to-left names (dusk::text over SheenBidi).
target_sources(dusk-studio-tests PRIVATE foundation_bidi_text.cpp)
target_link_libraries(dusk-studio-tests PRIVATE dusk_bidi_text dusk_sheenbidi)

# JUCE-free foundation helpers (dusk::text / dusk::fs / dusk::json) — no external deps.
target_sources(dusk-studio-tests PRIVATE
    foundation_text.cpp
    foundation_text_format.cpp
    foundation_vector_ops.cpp
    spin_lock.cpp
    foundation_fs.cpp
    foundation_atomic_file.cpp
    log_file.cpp
    ${CMAKE_SOURCE_DIR}/src/util/LogFile.cpp
    host_info.cpp
    ${CMAKE_SOURCE_DIR}/src/util/HostInfo.cpp
    foundation_special_locations.cpp
    ${CMAKE_SOURCE_DIR}/src/session/RecentSessions.cpp
    foundation_app_config_dir.cpp
    foundation_json.cpp
    foundation_audio_math.cpp
    foundation_int_delay_line.cpp
    foundation_spsc_index_fifo.cpp
    phase_analysis_feed.cpp
    bus_tone_eq.cpp
    ${CMAKE_SOURCE_DIR}/src/dsp/BusToneEq.cpp
    strip_gate.cpp
    ${CMAKE_SOURCE_DIR}/src/dsp/StripGate.cpp
    foundation_lagrange_interpolator.cpp
    foundation_windowed_sinc_interpolator.cpp
    foundation_midi_buffer.cpp
    foundation_midi_note_name.cpp
    foundation_planar_buffer.cpp
    foundation_rt_attributes.cpp
    midi_ring.cpp
    midi_collector.cpp
    lv2_state_paths.cpp)

# Native ALSA-seq MIDI backend - Linux-only (snd_seq_* in the same libasound the
# audio backend links). The loopback suite drives the real backend path in-
# process and SKIPs itself when /dev/snd/seq is absent (headless CI).
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_sources(dusk-studio-tests PRIVATE
        alsa_seq_midi.cpp
        ${CMAKE_SOURCE_DIR}/src/engine/midi/AlsaSeqMidi.cpp
        # ALSA audio backend: the wedged-I/O-thread abandon/park path needs no
        # hardware (test-injected thread body, PCMs never opened).
        alsa_thread_teardown.cpp
        ${CMAKE_SOURCE_DIR}/src/engine/alsa/AlsaAudioIODevice.cpp
        # AudioWorkerPool raises RT-denied workers through it; built without
        # RTKit here, so a test never reaches for the system bus.
        realtime_cpu_guard.cpp
        ${CMAKE_SOURCE_DIR}/src/engine/RealtimeKit.cpp)
    target_link_libraries(dusk-studio-tests PRIVATE asound)
    target_link_options(dusk-studio-tests PRIVATE
        "-Wl,--wrap=snd_seq_query_next_client"
        "-Wl,--wrap=renameat2" "-Wl,--wrap=link" "-Wl,--wrap=unlink" "-Wl,--wrap=fsync")
    add_executable(dusk-alsa-output-tests
        alsa_seq_output_schedule.cpp
        ${CMAKE_SOURCE_DIR}/src/engine/midi/AlsaSeqMidi.cpp
        ${CMAKE_SOURCE_DIR}/src/foundation/ThreadName.cpp)
    target_include_directories(dusk-alsa-output-tests PRIVATE ${CMAKE_SOURCE_DIR}/src)
    # A fortified poll() calls __poll_chk, which --wrap=poll cannot intercept.
    target_compile_options(dusk-alsa-output-tests PRIVATE -Wall -Wextra -Wpedantic -U_FORTIFY_SOURCE)
    target_link_libraries(dusk-alsa-output-tests PRIVATE asound Catch2::Catch2WithMain)
    foreach(symbol IN ITEMS
        snd_seq_open snd_seq_close snd_seq_set_client_name snd_seq_client_id
        snd_seq_create_simple_port snd_seq_nonblock snd_seq_set_client_pool_output snd_seq_query_next_client
        snd_seq_query_next_port snd_seq_connect_to snd_seq_disconnect_to
        snd_seq_alloc_named_queue snd_seq_control_queue snd_seq_drain_output
        snd_seq_get_queue_status snd_seq_queue_status_get_real_time
        snd_seq_free_queue snd_seq_drop_output snd_seq_event_output_direct
        snd_seq_poll_descriptors_count snd_seq_poll_descriptors
        snd_seq_poll_descriptors_revents poll)
        target_link_options(dusk-alsa-output-tests PRIVATE "-Wl,--wrap=${symbol}")
    endforeach()
    add_dependencies(dusk-studio-tests dusk-alsa-output-tests)
elseif(APPLE AND DUSKSTUDIO_NATIVE_COREMIDI)
    target_compile_definitions(dusk-studio-tests PRIVATE DUSKSTUDIO_HAS_NATIVE_COREMIDI=1)
endif()

# The JUCE MIDI fallback is the app's input path on macOS and Windows only, but
# how it binds to a device manager is plain JUCE, so every platform checks it.
target_sources(dusk-studio-tests PRIVATE
    juce_midi_input_binding.cpp
    ${CMAKE_SOURCE_DIR}/src/engine/midi/JuceMidiBackend.cpp)
target_link_libraries(dusk-studio-tests PRIVATE juce::juce_audio_devices)

# JUCE-free audio file I/O. Required: the src/ units under test read and write
# through this seam unconditionally. dusk_sndfile is resolved in the top-level
# CMakeLists (config package where available, plain library search otherwise).
target_sources(dusk-studio-tests PRIVATE
    audiofile_roundtrip.cpp
    waveform_peaks.cpp
    waveform_details.cpp
    audiofile_ab_null.cpp
    audiofile_buffered_reader.cpp
    reader_fill_pool.cpp
    audiofile_drain_pool.cpp
    ${CMAKE_SOURCE_DIR}/src/engine/audiofile/BufferedFileReader.cpp
    ${CMAKE_SOURCE_DIR}/src/engine/audiofile/ReaderFillPool.cpp
    ${CMAKE_SOURCE_DIR}/src/engine/audiofile/FileReader.cpp
    ${CMAKE_SOURCE_DIR}/src/engine/audiofile/WaveformPeaks.cpp
    ${CMAKE_SOURCE_DIR}/src/engine/audiofile/FileWriter.cpp
    ${CMAKE_SOURCE_DIR}/src/engine/audiofile/ThreadedFileWriter.cpp
    ${CMAKE_SOURCE_DIR}/src/engine/audiofile/WriterDrainPool.cpp)
target_link_libraries(dusk-studio-tests PRIVATE dusk_sndfile)
target_link_libraries(dusk-studio-tests PRIVATE dusk_sfz_dependencies)
if(TARGET duskstudio-pin-check)
    add_dependencies(dusk-studio-tests duskstudio-pin-check)
endif()

if(DUSK_PLUGINS_PATH)
    # Built-in units are the app's own static libraries of the donor's DAF
    # plug-ins, defined beside the app, so a no-donor build has none to test.
    if(TARGET dusk_daf_tape_echo_2 AND TARGET dusk_daf_duskverb_2
       AND TARGET dusk_daf_tape_machine_2 AND TARGET dusk_daf_sunset)
        target_sources(dusk-studio-tests PRIVATE
            builtin_tape_echo_2.cpp
            builtin_duskverb_2.cpp
            builtin_tape_unit.cpp
            builtin_synth_unit.cpp)
        target_include_directories(dusk-studio-tests SYSTEM PRIVATE
            ${DUSK_PLUGINS_PATH}/plugins/DuskVerb/core)
        target_link_libraries(dusk-studio-tests PRIVATE
            dusk_daf_tape_echo_2
            dusk_daf_duskverb_2
            dusk_daf_sunset)
        target_compile_definitions(dusk-studio-tests PRIVATE DUSKSTUDIO_HAS_DAF_UNITS=1)
    endif()
endif()

# The Dear ImGui widget kit and one console strip drawn through it, headlessly: no
# window, no GL and no compositor, so the frame-cost work the GUI tower rests on has a
# regression test that runs everywhere. Gated on the DAF checkout's in-tree kit
# in, the same way the app gates the native notepad on it. Dear ImGui's own translation
# units are compiled here directly - the framework's bridge is what needs DGL, the
# widgets do not.
if(EXISTS "${DUSKSTUDIO_DAF_WIDGETS_SOURCE_DIR}/imgui/DearImGui/imgui.h")
    target_sources(dusk-studio-tests PRIVATE
        imgui_widget_kit.cpp
        imgui_alert_view.cpp
        imgui_context_menu.cpp
        imgui_io_config_view.cpp
        imgui_hardware_insert_view.cpp
        imgui_freeze_view.cpp
        imgui_plugin_picker_view.cpp
        imgui_console_strip.cpp
        imgui_console_sends.cpp
        imgui_mastering_page.cpp
        imgui_render_progress.cpp
        imgui_console_comp.cpp
        imgui_console_eq.cpp
        imgui_console_bus.cpp
        imgui_aux_columns.cpp
        imgui_panel_controls.cpp
        imgui_panel_text.cpp
        imgui_panel_text_items.cpp
        imgui_console_master.cpp
        imgui_console_tooltips.cpp
        startup_recent_dates.cpp
        ${CMAKE_SOURCE_DIR}/src/ui/AlertLayout.cpp
        ${CMAKE_SOURCE_DIR}/src/ui/imgui/AlertView.cpp
        ${CMAKE_SOURCE_DIR}/src/ui/imgui/ContextMenuView.cpp
        ${CMAKE_SOURCE_DIR}/src/ui/imgui/IoConfigView.cpp
        ${CMAKE_SOURCE_DIR}/src/ui/imgui/MasteringPageView.cpp
        ${CMAKE_SOURCE_DIR}/src/ui/imgui/RenderProgressView.cpp
        ${CMAKE_SOURCE_DIR}/src/ui/imgui/HardwareInsertView.cpp
        ${CMAKE_SOURCE_DIR}/src/ui/imgui/FreezeView.cpp
        ${CMAKE_SOURCE_DIR}/src/ui/imgui/PluginPickerView.cpp
        ${CMAKE_SOURCE_DIR}/src/ui/console/ChannelStripView.cpp
        ${CMAKE_SOURCE_DIR}/src/ui/console/SendsSection.cpp
        ${CMAKE_SOURCE_DIR}/src/ui/imgui/AuxSendsView.cpp
        ${CMAKE_SOURCE_DIR}/src/ui/console/BusStripView.cpp
        ${CMAKE_SOURCE_DIR}/src/ui/imgui/BusEqView.cpp
        ${CMAKE_SOURCE_DIR}/src/ui/console/AuxReturnView.cpp
        ${CMAKE_SOURCE_DIR}/src/ui/console/AuxSourcesView.cpp
        ${CMAKE_SOURCE_DIR}/src/ui/imgui/PanelMeasure.cpp
        ${CMAKE_SOURCE_DIR}/src/ui/console/CompSection.cpp
        ${CMAKE_SOURCE_DIR}/src/ui/console/EqSection.cpp
        ${CMAKE_SOURCE_DIR}/src/ui/imgui/DuskTheme.cpp
        ${CMAKE_SOURCE_DIR}/src/ui/imgui/PanelControls.cpp
        ${CMAKE_SOURCE_DIR}/src/ui/imgui/PanelText.cpp
        ${CMAKE_SOURCE_DIR}/src/ui/imgui/PanelFontFallback.cpp
        ${CMAKE_SOURCE_DIR}/src/ui/imgui/PanelTextItems.cpp
        ${CMAKE_SOURCE_DIR}/src/ui/imgui/StartupView.cpp
        ${CMAKE_SOURCE_DIR}/src/ui/console/MasterStripView.cpp
        ${CMAKE_SOURCE_DIR}/src/ui/console/TapeModule.cpp
        ${CMAKE_SOURCE_DIR}/tools/gui-spike/ChannelStripView.cpp
        ${DUSKSTUDIO_DAF_WIDGETS_SOURCE_DIR}/dusk/DuskWidgets.cpp
        ${DUSKSTUDIO_DAF_WIDGETS_SOURCE_DIR}/imgui/DearImGui/imgui.cpp
        ${DUSKSTUDIO_DAF_WIDGETS_SOURCE_DIR}/imgui/DearImGui/imgui_draw.cpp
        ${DUSKSTUDIO_DAF_WIDGETS_SOURCE_DIR}/imgui/DearImGui/imgui_tables.cpp
        ${DUSKSTUDIO_DAF_WIDGETS_SOURCE_DIR}/imgui/DearImGui/imgui_widgets.cpp
        ${DUSKSTUDIO_DAF_SOURCE_DIR}/dgl/src/Resources.cpp
        ${DUSKSTUDIO_DAF_SOURCE_DIR}/dgl/src/ResourcesBold.cpp)
    target_include_directories(dusk-studio-tests SYSTEM PRIVATE
        ${DUSKSTUDIO_DAF_WIDGETS_SOURCE_DIR}/imgui
        ${DUSKSTUDIO_DAF_WIDGETS_SOURCE_DIR}/dusk
        ${DUSKSTUDIO_DAF_SOURCE_DIR}/dgl)
    target_link_libraries(dusk-studio-tests PRIVATE dusk_cjk_font)
    # Dear ImGui is vendored third-party code and does not build clean under this
    # target's warning set. The app silences it the same way for dgl-opengl3.
    set_source_files_properties(
        ${DUSKSTUDIO_DAF_WIDGETS_SOURCE_DIR}/imgui/DearImGui/imgui.cpp
        ${DUSKSTUDIO_DAF_WIDGETS_SOURCE_DIR}/imgui/DearImGui/imgui_draw.cpp
        ${DUSKSTUDIO_DAF_WIDGETS_SOURCE_DIR}/imgui/DearImGui/imgui_tables.cpp
        ${DUSKSTUDIO_DAF_WIDGETS_SOURCE_DIR}/imgui/DearImGui/imgui_widgets.cpp
        PROPERTIES COMPILE_OPTIONS "$<IF:$<CXX_COMPILER_ID:MSVC>,/w,-w>")
endif()

if(TARGET DuskStudioBinaryIcon)
    target_sources(dusk-studio-tests PRIVATE sfz_artwork_decode.cpp ${CMAKE_SOURCE_DIR}/src/ui/imgui/SfzArtwork.cpp)
    target_link_libraries(dusk-studio-tests PRIVATE DuskStudioBinaryIcon)
endif()

target_compile_definitions(dusk-studio-tests PRIVATE
    DUSKSTUDIO_VERSION_STRING="${PROJECT_VERSION}"
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_PLUGINHOST_LV2=1
    JUCE_STANDALONE_APPLICATION=1
    $<$<BOOL:${DUSKSTUDIO_JUCE_HAS_FREE_ADD_FORMATS}>:DUSKSTUDIO_JUCE_HAS_FREE_ADD_FORMATS=1>
    DUSKSTUDIO_SOURCE_DIR="${CMAKE_SOURCE_DIR}")

# Gate native CLAP tests + sources to match the app build. The bundle-load test
# follows the same platform implementation selected by DUSKSTUDIO_NATIVE_CLAP.
if(DUSKSTUDIO_NATIVE_CLAP)
    target_compile_definitions(dusk-studio-tests PRIVATE
        DUSKSTUDIO_MULTI_BUS_CLAP_FIXTURE_PATH="$<TARGET_FILE:dusk-studio-multi-bus-clap-fixture>")
    add_dependencies(dusk-studio-tests dusk-studio-multi-bus-clap-fixture)

    # These land beside the multi-bus fixture at the build root rather than in
    # this subdirectory, so DUSKSTUDIO_FIXTURE_DIR=<build-tests> resolves them
    # all the same way. The generator expression keeps a multi-config generator
    # from appending /<Config> to that path.
    add_library(dusk-studio-panic-probe-clap-fixture MODULE
        fixtures/panic_probe_clap.cpp)
    add_library(dusk-studio-no-window-clap-fixture MODULE
        fixtures/no_window_clap.cpp)
    add_library(dusk-studio-param-touch-clap-fixture MODULE
        fixtures/param_touch_clap.cpp)
    add_library(dusk-studio-latency-clap-fixture MODULE
        fixtures/latency_clap.cpp)
    foreach(clapFixture
            dusk-studio-panic-probe-clap-fixture
            dusk-studio-no-window-clap-fixture
            dusk-studio-param-touch-clap-fixture
            dusk-studio-latency-clap-fixture)
        set_target_properties(${clapFixture} PROPERTIES
            PREFIX ""
            SUFFIX ".clap"
            LIBRARY_OUTPUT_DIRECTORY "$<1:${CMAKE_BINARY_DIR}>")
        target_compile_features(${clapFixture} PRIVATE cxx_std_17)
        target_include_directories(${clapFixture} PRIVATE
            ${CMAKE_SOURCE_DIR}/external/clap/include)
        add_dependencies(dusk-studio-tests ${clapFixture})
    endforeach()
    target_compile_definitions(dusk-studio-tests PRIVATE
        DUSKSTUDIO_PANIC_PROBE_CLAP_FIXTURE_PATH="$<TARGET_FILE:dusk-studio-panic-probe-clap-fixture>"
        DUSKSTUDIO_NO_WINDOW_CLAP_FIXTURE_PATH="$<TARGET_FILE:dusk-studio-no-window-clap-fixture>"
        DUSKSTUDIO_LATENCY_CLAP_FIXTURE_PATH="$<TARGET_FILE:dusk-studio-latency-clap-fixture>")
    set_property(SOURCE clap_instance_process.cpp clap_host_state_flush.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        DUSKSTUDIO_PARAM_TOUCH_CLAP_FIXTURE_PATH="$<TARGET_FILE:dusk-studio-param-touch-clap-fixture>")

    if(APPLE)
        # The directory-bundle resolver test needs a valid Mach-O image that
        # dlopen can safely inspect. Copying the running test executable aborts
        # inside dyld on current macOS instead of returning a load error.
        add_library(dusk-studio-non-clap-fixture MODULE
            fixtures/non_clap_module.cpp)
        set_target_properties(dusk-studio-non-clap-fixture PROPERTIES
            PREFIX ""
            SUFFIX ".dylib")
        target_compile_features(dusk-studio-non-clap-fixture PRIVATE cxx_std_17)
        target_compile_definitions(dusk-studio-tests PRIVATE
            DUSKSTUDIO_NON_CLAP_FIXTURE_PATH="$<TARGET_FILE:dusk-studio-non-clap-fixture>")
        add_dependencies(dusk-studio-tests dusk-studio-non-clap-fixture)
    endif()
    target_sources(dusk-studio-tests PRIVATE
        clap_bundle_load.cpp
        clap_instance_process.cpp
        clap_ab_nulltest.cpp
        clap_native_slot.cpp
        clap_scanner.cpp
        clap_params.cpp
        clap_host_thread_check.cpp
        clap_host_state_flush.cpp
        ${CMAKE_SOURCE_DIR}/src/engine/clap/ClapBundle.cpp
        ${CMAKE_SOURCE_DIR}/src/engine/clap/ClapHost.cpp
        ${CMAKE_SOURCE_DIR}/src/engine/clap/ClapInstance.cpp
        ${CMAKE_SOURCE_DIR}/src/engine/clap/ClapScanner.cpp)
    target_compile_definitions(dusk-studio-tests PRIVATE DUSKSTUDIO_HAS_NATIVE_CLAP=1)
endif()

if(NOT DUSKSTUDIO_NATIVE_LV2)
    set(DUSKSTUDIO_MIDI_PROBE_LV2_BUNDLE
        "${CMAKE_CURRENT_BINARY_DIR}/midi-probe-fixture.lv2")
    file(MAKE_DIRECTORY "${DUSKSTUDIO_MIDI_PROBE_LV2_BUNDLE}")
    file(READ "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/midi_probe_manifest.ttl" manifest)
    string(REPLACE "midi_probe_fixture.so" "midi_probe_fixture${CMAKE_SHARED_MODULE_SUFFIX}" manifest "${manifest}")
    file(CONFIGURE OUTPUT "${DUSKSTUDIO_MIDI_PROBE_LV2_BUNDLE}/manifest.ttl" CONTENT "${manifest}" @ONLY)
    configure_file(fixtures/midi_probe_plugin.ttl
        "${DUSKSTUDIO_MIDI_PROBE_LV2_BUNDLE}/midi_probe_plugin.ttl" COPYONLY)
    add_library(dusk-studio-midi-probe-lv2-fixture MODULE fixtures/midi_probe_lv2.cpp)
    set_target_properties(dusk-studio-midi-probe-lv2-fixture PROPERTIES
        PREFIX ""
        OUTPUT_NAME "midi_probe_fixture"
        LIBRARY_OUTPUT_DIRECTORY "$<1:${DUSKSTUDIO_MIDI_PROBE_LV2_BUNDLE}>"
        RUNTIME_OUTPUT_DIRECTORY "$<1:${DUSKSTUDIO_MIDI_PROBE_LV2_BUNDLE}>")
    target_compile_features(dusk-studio-midi-probe-lv2-fixture PRIVATE cxx_std_17)
    if(TARGET juce_audio_processors_headless)
        set(lv2Module juce_audio_processors_headless)
    else()
        set(lv2Module juce_audio_processors)
    endif()
    target_include_directories(dusk-studio-midi-probe-lv2-fixture PRIVATE
        "${DUSKSTUDIO_JUCE_SOURCE_DIR}/modules/${lv2Module}/format_types/LV2_SDK/lv2")
    set_property(SOURCE plugin_search_paths.cpp APPEND PROPERTY COMPILE_DEFINITIONS
        DUSKSTUDIO_MIDI_PROBE_LV2_FIXTURE_PATH="${DUSKSTUDIO_MIDI_PROBE_LV2_BUNDLE}")
    add_dependencies(dusk-studio-tests dusk-studio-midi-probe-lv2-fixture)
endif()

# Native LV2 host — lilv/suil (ISC), ON when the dev libs are present (detected in
# the top-level CMakeLists; PkgConfig::LILV etc. are GLOBAL imported targets).
if(DUSKSTUDIO_NATIVE_LV2)
    set(DUSKSTUDIO_FILE_STATE_LV2_BUNDLE
        "${CMAKE_CURRENT_BINARY_DIR}/file-state-fixture.lv2")
    set(DUSKSTUDIO_MANY_PATCH_LV2_BUNDLE
        "${CMAKE_CURRENT_BINARY_DIR}/many-patch-fixture.lv2")
    set(DUSKSTUDIO_WORKER_LV2_BUNDLE
        "${CMAKE_CURRENT_BINARY_DIR}/worker-fixture.lv2")
    set(DUSKSTUDIO_MIDI_PROBE_LV2_BUNDLE
        "${CMAKE_CURRENT_BINARY_DIR}/midi-probe-fixture.lv2")
    set(DUSKSTUDIO_STATE_PROBE_LV2_BUNDLE
        "${CMAKE_CURRENT_BINARY_DIR}/state-probe-fixture.lv2")
    file(MAKE_DIRECTORY "${DUSKSTUDIO_FILE_STATE_LV2_BUNDLE}")
    file(MAKE_DIRECTORY "${DUSKSTUDIO_MANY_PATCH_LV2_BUNDLE}")
    file(MAKE_DIRECTORY "${DUSKSTUDIO_WORKER_LV2_BUNDLE}")
    file(MAKE_DIRECTORY "${DUSKSTUDIO_MIDI_PROBE_LV2_BUNDLE}")
    file(MAKE_DIRECTORY "${DUSKSTUDIO_STATE_PROBE_LV2_BUNDLE}")
    configure_file(fixtures/file_state_manifest.ttl
        "${DUSKSTUDIO_FILE_STATE_LV2_BUNDLE}/manifest.ttl" COPYONLY)
    # The bundle only declares a UI where one can be built: the fixture UI is an
    # X11 widget, which is what the LV2 editor embeds on this platform.
    set(DUSKSTUDIO_FILE_STATE_UI_DEFINITION "")
    set(DUSKSTUDIO_FILE_STATE_UI_REFERENCE "")
    if(UNIX AND NOT APPLE)
        set(DUSKSTUDIO_FILE_STATE_UI_DEFINITION
"<urn:duskstudio:test:file-state#ui>
    a ui:X11UI ;
    ui:binary <file_state_ui.so> ;
    lv2:requiredFeature ui:parent , urid:map ;
    lv2:optionalFeature ui:noUserResize .
")
        set(DUSKSTUDIO_FILE_STATE_UI_REFERENCE
            "    ui:ui <urn:duskstudio:test:file-state#ui> ;\n")
    endif()
    configure_file(fixtures/file_state_plugin.ttl.in
        "${DUSKSTUDIO_FILE_STATE_LV2_BUNDLE}/file_state_plugin.ttl" @ONLY)
    add_library(dusk-studio-file-state-lv2-fixture MODULE
        fixtures/file_state_lv2.cpp)
    set_target_properties(dusk-studio-file-state-lv2-fixture PROPERTIES
        PREFIX ""
        OUTPUT_NAME "file_state_fixture"
        # A generator expression prevents multi-config generators from appending
        # /<Config>, which would put the module somewhere manifest.ttl cannot find.
        LIBRARY_OUTPUT_DIRECTORY "$<1:${DUSKSTUDIO_FILE_STATE_LV2_BUNDLE}>")
    target_compile_features(dusk-studio-file-state-lv2-fixture PRIVATE cxx_std_17)
    target_link_libraries(dusk-studio-file-state-lv2-fixture PRIVATE PkgConfig::LV2)

    if(UNIX AND NOT APPLE)
        add_library(dusk-studio-file-state-lv2-ui-fixture MODULE
            fixtures/file_state_ui.cpp)
        set_target_properties(dusk-studio-file-state-lv2-ui-fixture PROPERTIES
            PREFIX ""
            OUTPUT_NAME "file_state_ui"
            LIBRARY_OUTPUT_DIRECTORY "$<1:${DUSKSTUDIO_FILE_STATE_LV2_BUNDLE}>")
        target_compile_features(dusk-studio-file-state-lv2-ui-fixture PRIVATE cxx_std_17)
        target_link_libraries(dusk-studio-file-state-lv2-ui-fixture PRIVATE PkgConfig::LV2 X11)
        add_dependencies(dusk-studio-tests dusk-studio-file-state-lv2-ui-fixture)

        add_executable(dusk-lv2-editor-tests
            lv2_editor_lifetime.cpp
            ${CMAKE_SOURCE_DIR}/src/engine/hosting/InsertAdapter.cpp
            ${CMAKE_SOURCE_DIR}/src/engine/lv2/Lv2Bundle.cpp
            ${CMAKE_SOURCE_DIR}/src/engine/lv2/Lv2Instance.cpp
            ${CMAKE_SOURCE_DIR}/src/engine/lv2/Lv2Editor.cpp
            ${CMAKE_SOURCE_DIR}/src/engine/lv2/Lv2Worker.cpp
            ${CMAKE_SOURCE_DIR}/src/foundation/FolderRoute.cpp
            ${CMAKE_SOURCE_DIR}/src/foundation/RtWakeEvent.cpp
            ${CMAKE_SOURCE_DIR}/src/foundation/ThreadName.cpp
            ${CMAKE_SOURCE_DIR}/src/session/SessionBackups.cpp)
        target_compile_features(dusk-lv2-editor-tests PRIVATE cxx_std_17)
        target_include_directories(dusk-lv2-editor-tests PRIVATE ${CMAKE_SOURCE_DIR}/src)
        target_compile_definitions(dusk-lv2-editor-tests PRIVATE
            DUSKSTUDIO_FILE_STATE_LV2_FIXTURE_PATH="${DUSKSTUDIO_FILE_STATE_LV2_BUNDLE}")
        target_link_libraries(dusk-lv2-editor-tests PRIVATE Catch2::Catch2WithMain
            PkgConfig::LILV PkgConfig::SUIL PkgConfig::LV2 X11 Threads::Threads ${CMAKE_DL_LIBS})
        add_dependencies(dusk-lv2-editor-tests
            dusk-studio-file-state-lv2-fixture dusk-studio-file-state-lv2-ui-fixture)
        add_dependencies(dusk-studio-tests dusk-lv2-editor-tests)
        add_test(NAME lv2-editor-lifetime
            COMMAND ${CMAKE_COMMAND} -E env DUSKSTUDIO_SELFTEST_TIMEOUT=20s
                ${CMAKE_SOURCE_DIR}/scripts/run-selftest-xvfb.sh
                $<TARGET_FILE:dusk-lv2-editor-tests>)
        set_tests_properties(lv2-editor-lifetime PROPERTIES RUN_SERIAL TRUE TIMEOUT 30)
    endif()

    set(DUSKSTUDIO_MANY_PATCH_PROPERTY_DEFINITIONS "")
    set(DUSKSTUDIO_MANY_PATCH_WRITABLE_PROPERTIES "")
    foreach(property_index RANGE 0 159)
        string(APPEND DUSKSTUDIO_MANY_PATCH_PROPERTY_DEFINITIONS
            "<urn:duskstudio:test:many-patches#p${property_index}>\n"
            "    a lv2:Parameter ; rdfs:label \"p${property_index}\" ;\n"
            "    rdfs:range atom:Float ; lv2:minimum 0.0 ;\n"
            "    lv2:maximum 200.0 ; lv2:default 0.0 .\n\n")
        if(property_index GREATER 0)
            string(APPEND DUSKSTUDIO_MANY_PATCH_WRITABLE_PROPERTIES ",\n                   ")
        endif()
        string(APPEND DUSKSTUDIO_MANY_PATCH_WRITABLE_PROPERTIES
            "<urn:duskstudio:test:many-patches#p${property_index}>")
    endforeach()
    configure_file(fixtures/many_patch_manifest.ttl
        "${DUSKSTUDIO_MANY_PATCH_LV2_BUNDLE}/manifest.ttl" COPYONLY)
    configure_file(fixtures/many_patch_plugin.ttl.in
        "${DUSKSTUDIO_MANY_PATCH_LV2_BUNDLE}/many_patch_plugin.ttl" @ONLY)
    add_library(dusk-studio-many-patch-lv2-fixture MODULE
        fixtures/many_patch_lv2.cpp)
    set_target_properties(dusk-studio-many-patch-lv2-fixture PROPERTIES
        PREFIX ""
        OUTPUT_NAME "many_patch_fixture"
        LIBRARY_OUTPUT_DIRECTORY "$<1:${DUSKSTUDIO_MANY_PATCH_LV2_BUNDLE}>")
    target_compile_features(dusk-studio-many-patch-lv2-fixture PRIVATE cxx_std_17)
    target_link_libraries(dusk-studio-many-patch-lv2-fixture PRIVATE PkgConfig::LV2)

    configure_file(fixtures/worker_manifest.ttl
        "${DUSKSTUDIO_WORKER_LV2_BUNDLE}/manifest.ttl" COPYONLY)
    configure_file(fixtures/worker_plugin.ttl
        "${DUSKSTUDIO_WORKER_LV2_BUNDLE}/worker_plugin.ttl" COPYONLY)
    add_library(dusk-studio-worker-lv2-fixture MODULE
        fixtures/worker_lv2.cpp)
    set_target_properties(dusk-studio-worker-lv2-fixture PROPERTIES
        PREFIX ""
        OUTPUT_NAME "worker_fixture"
        LIBRARY_OUTPUT_DIRECTORY "$<1:${DUSKSTUDIO_WORKER_LV2_BUNDLE}>")
    target_compile_features(dusk-studio-worker-lv2-fixture PRIVATE cxx_std_17)
    find_package(Threads REQUIRED)
    target_link_libraries(dusk-studio-worker-lv2-fixture PRIVATE PkgConfig::LV2 Threads::Threads)

    configure_file(fixtures/midi_probe_manifest.ttl
        "${DUSKSTUDIO_MIDI_PROBE_LV2_BUNDLE}/manifest.ttl" COPYONLY)
    configure_file(fixtures/midi_probe_plugin.ttl
        "${DUSKSTUDIO_MIDI_PROBE_LV2_BUNDLE}/midi_probe_plugin.ttl" COPYONLY)
    add_library(dusk-studio-midi-probe-lv2-fixture MODULE
        fixtures/midi_probe_lv2.cpp)
    set_target_properties(dusk-studio-midi-probe-lv2-fixture PROPERTIES
        PREFIX ""
        OUTPUT_NAME "midi_probe_fixture"
        LIBRARY_OUTPUT_DIRECTORY "$<1:${DUSKSTUDIO_MIDI_PROBE_LV2_BUNDLE}>")
    target_compile_features(dusk-studio-midi-probe-lv2-fixture PRIVATE cxx_std_17)
    target_link_libraries(dusk-studio-midi-probe-lv2-fixture PRIVATE PkgConfig::LV2)

    set(DUSKSTUDIO_MIDI_SEAM_LV2_BUNDLE "${CMAKE_CURRENT_BINARY_DIR}/midi-seam-probe-fixture.lv2")
    file(MAKE_DIRECTORY "${DUSKSTUDIO_MIDI_SEAM_LV2_BUNDLE}")
    configure_file(fixtures/midi_seam_probe_manifest.ttl
        "${DUSKSTUDIO_MIDI_SEAM_LV2_BUNDLE}/manifest.ttl" COPYONLY)
    configure_file(fixtures/midi_seam_probe_plugin.ttl
        "${DUSKSTUDIO_MIDI_SEAM_LV2_BUNDLE}/midi_seam_probe_plugin.ttl" COPYONLY)
    add_library(dusk-studio-midi-seam-lv2-fixture MODULE fixtures/midi_seam_probe_lv2.cpp)
    set_target_properties(dusk-studio-midi-seam-lv2-fixture PROPERTIES
        PREFIX ""
        OUTPUT_NAME "midi_seam_probe_fixture"
        LIBRARY_OUTPUT_DIRECTORY "$<1:${DUSKSTUDIO_MIDI_SEAM_LV2_BUNDLE}>")
    target_compile_features(dusk-studio-midi-seam-lv2-fixture PRIVATE cxx_std_17)
    target_link_libraries(dusk-studio-midi-seam-lv2-fixture PRIVATE PkgConfig::LV2)
    add_dependencies(dusk-studio-tests dusk-studio-midi-seam-lv2-fixture)

    configure_file(fixtures/state_probe_manifest.ttl
        "${DUSKSTUDIO_STATE_PROBE_LV2_BUNDLE}/manifest.ttl" COPYONLY)
    configure_file(fixtures/state_probe_plugin.ttl
        "${DUSKSTUDIO_STATE_PROBE_LV2_BUNDLE}/state_probe_plugin.ttl" COPYONLY)
    add_library(dusk-studio-state-probe-lv2-fixture MODULE
        fixtures/state_probe_lv2.cpp)
    set_target_properties(dusk-studio-state-probe-lv2-fixture PROPERTIES
        PREFIX ""
        OUTPUT_NAME "state_probe_fixture"
        LIBRARY_OUTPUT_DIRECTORY "$<1:${DUSKSTUDIO_STATE_PROBE_LV2_BUNDLE}>")
    target_compile_features(dusk-studio-state-probe-lv2-fixture PRIVATE cxx_std_17)
    target_link_libraries(dusk-studio-state-probe-lv2-fixture PRIVATE PkgConfig::LV2)

    target_sources(dusk-studio-tests PRIVATE
        lv2_bundle_load.cpp
        plugin_scan_lv2.cpp
        lv2_file_state.cpp
        lv2_patch_feedback.cpp
        lv2_instance_process.cpp
        lv2_midi_probe.cpp
        lv2_native_slot.cpp
        lv2_state_revision.cpp
        lv2_worker.cpp
        ${CMAKE_SOURCE_DIR}/src/engine/lv2/Lv2Bundle.cpp
        ${CMAKE_SOURCE_DIR}/src/engine/lv2/Lv2Instance.cpp
        ${CMAKE_SOURCE_DIR}/src/engine/lv2/Lv2Scanner.cpp
        ${CMAKE_SOURCE_DIR}/src/engine/lv2/Lv2Worker.cpp)
    target_link_libraries(dusk-studio-tests PRIVATE PkgConfig::LILV PkgConfig::SUIL PkgConfig::LV2)
    target_compile_definitions(dusk-studio-tests PRIVATE
        DUSKSTUDIO_HAS_NATIVE_LV2=1
        DUSKSTUDIO_FILE_STATE_LV2_FIXTURE_PATH="${DUSKSTUDIO_FILE_STATE_LV2_BUNDLE}"
        DUSKSTUDIO_MANY_PATCH_LV2_FIXTURE_PATH="${DUSKSTUDIO_MANY_PATCH_LV2_BUNDLE}"
        DUSKSTUDIO_WORKER_LV2_FIXTURE_PATH="${DUSKSTUDIO_WORKER_LV2_BUNDLE}"
        DUSKSTUDIO_MIDI_PROBE_LV2_FIXTURE_PATH="${DUSKSTUDIO_MIDI_PROBE_LV2_BUNDLE}"
        DUSKSTUDIO_STATE_PROBE_LV2_FIXTURE_PATH="${DUSKSTUDIO_STATE_PROBE_LV2_BUNDLE}")
    add_dependencies(dusk-studio-tests
        dusk-studio-file-state-lv2-fixture
        dusk-studio-many-patch-lv2-fixture
        dusk-studio-worker-lv2-fixture
        dusk-studio-midi-probe-lv2-fixture
        dusk-studio-state-probe-lv2-fixture)

    # The app itself is checked by the Linux CI build, which builds it; this tree
    # builds only the test binary and the plug-in host, which link the same mix.
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        set(_duskstudio_lv2_isolated_binaries $<TARGET_FILE:dusk-studio-tests>)
        if(TARGET dusk-studio-plugin-host)
            list(APPEND _duskstudio_lv2_isolated_binaries $<TARGET_FILE:dusk-studio-plugin-host>)
        endif()
        add_test(NAME lv2-symbol-isolation
            COMMAND ${CMAKE_SOURCE_DIR}/tools/lv2-symbol-isolation.sh ${_duskstudio_lv2_isolated_binaries})
        unset(_duskstudio_lv2_isolated_binaries)
    endif()
endif()

if(DUSKSTUDIO_NATIVE_CLAP OR DUSKSTUDIO_NATIVE_LV2 OR DUSKSTUDIO_NATIVE_VST3)
    target_sources(dusk-studio-tests PRIVATE native_instrument_process.cpp)
endif()

# Native VST3 host — SDK hosting subset (see the dusk-vst3-hosting target in the
# top-level CMakeLists), ON when the external/vst3sdk submodule is initialized.
if(DUSKSTUDIO_NATIVE_VST3)
    set(DUSKSTUDIO_VST3SDK_DIR "${CMAKE_SOURCE_DIR}/external/vst3sdk")
    set(public_sdk_SOURCE_DIR "${DUSKSTUDIO_VST3SDK_DIR}/public.sdk")
    list(APPEND CMAKE_MODULE_PATH "${DUSKSTUDIO_VST3SDK_DIR}/cmake/modules")
    set(SMTG_CREATE_PLUGIN_LINK OFF CACHE BOOL "" FORCE)
    set(SMTG_CREATE_MODULE_INFO OFF CACHE BOOL "" FORCE)
    set(SMTG_RUN_VST_VALIDATOR OFF CACHE BOOL "" FORCE)
    include(SMTG_DetectPlatform)
    smtg_detect_platform()
    include(SMTG_AddVST3Library)

    # smtg_add_vst3plugin's Linux branch builds both LIBRARY_OUTPUT_DIRECTORY and
    # SMTG_PLUGIN_PACKAGE_PATH from CMAKE_BUILD_TYPE, which a multi-config
    # generator leaves empty. The package path then loses its configuration
    # segment while CMake appends the configuration to the output directory
    # itself, so the fixture's .so lands one level below where its bundle says
    # it is and every test that loads it fails at dlopen. Fail here instead,
    # where the cause is visible.
    get_property(_dusk_multi_config GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND _dusk_multi_config)
        message(FATAL_ERROR
            "The Linux test build needs a single-configuration generator for the "
            "VST3 fixture bundle. Configure with -G Ninja -DCMAKE_BUILD_TYPE=Release.")
    endif()

    set_target_properties(dusk-vst3-hosting PROPERTIES POSITION_INDEPENDENT_CODE ON)
    smtg_add_vst3plugin(dusk-studio-runtime-relayout-vst3-fixture
        fixtures/runtime_relayout_vst3.cpp
        ${DUSKSTUDIO_VST3SDK_DIR}/public.sdk/source/common/pluginview.cpp
        ${DUSKSTUDIO_VST3SDK_DIR}/public.sdk/source/main/moduleinit.cpp
        ${DUSKSTUDIO_VST3SDK_DIR}/public.sdk/source/main/pluginfactory.cpp
        ${DUSKSTUDIO_VST3SDK_DIR}/public.sdk/source/vst/vstbus.cpp
        ${DUSKSTUDIO_VST3SDK_DIR}/public.sdk/source/vst/vstcomponentbase.cpp
        ${DUSKSTUDIO_VST3SDK_DIR}/public.sdk/source/vst/vsteditcontroller.cpp
        ${DUSKSTUDIO_VST3SDK_DIR}/public.sdk/source/vst/vstparameters.cpp
        ${DUSKSTUDIO_VST3SDK_DIR}/public.sdk/source/vst/vstsinglecomponenteffect.cpp)
    target_link_libraries(dusk-studio-runtime-relayout-vst3-fixture
        PRIVATE dusk-vst3-hosting)
    target_compile_definitions(dusk-studio-runtime-relayout-vst3-fixture
        PRIVATE PROJECT_INCLUDES_VSTEDITCONTROLLER=1)
    get_target_property(DUSKSTUDIO_RUNTIME_RELAYOUT_VST3_BUNDLE
        dusk-studio-runtime-relayout-vst3-fixture SMTG_PLUGIN_PACKAGE_PATH)

    smtg_add_vst3plugin(dusk-studio-panic-probe-vst3-fixture
        fixtures/panic_probe_vst3.cpp
        ${DUSKSTUDIO_VST3SDK_DIR}/public.sdk/source/common/pluginview.cpp
        ${DUSKSTUDIO_VST3SDK_DIR}/public.sdk/source/main/moduleinit.cpp
        ${DUSKSTUDIO_VST3SDK_DIR}/public.sdk/source/main/pluginfactory.cpp
        ${DUSKSTUDIO_VST3SDK_DIR}/public.sdk/source/vst/vstbus.cpp
        ${DUSKSTUDIO_VST3SDK_DIR}/public.sdk/source/vst/vstcomponentbase.cpp
        ${DUSKSTUDIO_VST3SDK_DIR}/public.sdk/source/vst/vsteditcontroller.cpp
        ${DUSKSTUDIO_VST3SDK_DIR}/public.sdk/source/vst/vstparameters.cpp
        ${DUSKSTUDIO_VST3SDK_DIR}/public.sdk/source/vst/vstsinglecomponenteffect.cpp)
    target_link_libraries(dusk-studio-panic-probe-vst3-fixture
        PRIVATE dusk-vst3-hosting)
    target_compile_definitions(dusk-studio-panic-probe-vst3-fixture
        PRIVATE PROJECT_INCLUDES_VSTEDITCONTROLLER=1)
    get_target_property(DUSKSTUDIO_PANIC_PROBE_VST3_BUNDLE
        dusk-studio-panic-probe-vst3-fixture SMTG_PLUGIN_PACKAGE_PATH)

    smtg_add_vst3plugin(dusk-studio-crash-state-vst3-fixture
        fixtures/crash_state_vst3.cpp
        ${DUSKSTUDIO_VST3SDK_DIR}/public.sdk/source/common/pluginview.cpp
        ${DUSKSTUDIO_VST3SDK_DIR}/public.sdk/source/main/moduleinit.cpp
        ${DUSKSTUDIO_VST3SDK_DIR}/public.sdk/source/main/pluginfactory.cpp
        ${DUSKSTUDIO_VST3SDK_DIR}/public.sdk/source/vst/vstbus.cpp
        ${DUSKSTUDIO_VST3SDK_DIR}/public.sdk/source/vst/vstcomponentbase.cpp
        ${DUSKSTUDIO_VST3SDK_DIR}/public.sdk/source/vst/vsteditcontroller.cpp
        ${DUSKSTUDIO_VST3SDK_DIR}/public.sdk/source/vst/vstparameters.cpp
        ${DUSKSTUDIO_VST3SDK_DIR}/public.sdk/source/vst/vstsinglecomponenteffect.cpp)
    target_link_libraries(dusk-studio-crash-state-vst3-fixture PRIVATE dusk-vst3-hosting)
    target_compile_definitions(dusk-studio-crash-state-vst3-fixture
        PRIVATE PROJECT_INCLUDES_VSTEDITCONTROLLER=1)

    smtg_add_vst3plugin(dusk-studio-split-state-vst3-fixture
        fixtures/split_state_vst3.cpp
        ${DUSKSTUDIO_VST3SDK_DIR}/public.sdk/source/common/pluginview.cpp
        ${DUSKSTUDIO_VST3SDK_DIR}/public.sdk/source/main/moduleinit.cpp
        ${DUSKSTUDIO_VST3SDK_DIR}/public.sdk/source/main/pluginfactory.cpp
        ${DUSKSTUDIO_VST3SDK_DIR}/public.sdk/source/vst/vstaudioeffect.cpp
        ${DUSKSTUDIO_VST3SDK_DIR}/public.sdk/source/vst/vstbus.cpp
        ${DUSKSTUDIO_VST3SDK_DIR}/public.sdk/source/vst/vstcomponent.cpp
        ${DUSKSTUDIO_VST3SDK_DIR}/public.sdk/source/vst/vstcomponentbase.cpp
        ${DUSKSTUDIO_VST3SDK_DIR}/public.sdk/source/vst/vsteditcontroller.cpp
        ${DUSKSTUDIO_VST3SDK_DIR}/public.sdk/source/vst/vstparameters.cpp)
    target_link_libraries(dusk-studio-split-state-vst3-fixture PRIVATE dusk-vst3-hosting)
    target_compile_definitions(dusk-studio-split-state-vst3-fixture
        PRIVATE PROJECT_INCLUDES_VSTEDITCONTROLLER=1)
    get_target_property(DUSKSTUDIO_SPLIT_STATE_VST3_BUNDLE
        dusk-studio-split-state-vst3-fixture SMTG_PLUGIN_PACKAGE_PATH)

    smtg_add_vst3plugin(dusk-studio-state-probe-vst3-fixture
        fixtures/state_probe_vst3.cpp
        ${DUSKSTUDIO_VST3SDK_DIR}/public.sdk/source/common/pluginview.cpp
        ${DUSKSTUDIO_VST3SDK_DIR}/public.sdk/source/main/moduleinit.cpp
        ${DUSKSTUDIO_VST3SDK_DIR}/public.sdk/source/main/pluginfactory.cpp
        ${DUSKSTUDIO_VST3SDK_DIR}/public.sdk/source/vst/vstbus.cpp
        ${DUSKSTUDIO_VST3SDK_DIR}/public.sdk/source/vst/vstcomponentbase.cpp
        ${DUSKSTUDIO_VST3SDK_DIR}/public.sdk/source/vst/vsteditcontroller.cpp
        ${DUSKSTUDIO_VST3SDK_DIR}/public.sdk/source/vst/vstparameters.cpp
        ${DUSKSTUDIO_VST3SDK_DIR}/public.sdk/source/vst/vstsinglecomponenteffect.cpp)
    target_link_libraries(dusk-studio-state-probe-vst3-fixture PRIVATE dusk-vst3-hosting)
    target_compile_definitions(dusk-studio-state-probe-vst3-fixture
        PRIVATE PROJECT_INCLUDES_VSTEDITCONTROLLER=1)
    get_target_property(DUSKSTUDIO_STATE_PROBE_VST3_BUNDLE
        dusk-studio-state-probe-vst3-fixture SMTG_PLUGIN_PACKAGE_PATH)

    smtg_add_vst3plugin(dusk-studio-many-params-vst3-fixture
        fixtures/many_params_vst3.cpp
        ${DUSKSTUDIO_VST3SDK_DIR}/public.sdk/source/common/pluginview.cpp
        ${DUSKSTUDIO_VST3SDK_DIR}/public.sdk/source/main/moduleinit.cpp
        ${DUSKSTUDIO_VST3SDK_DIR}/public.sdk/source/main/pluginfactory.cpp
        ${DUSKSTUDIO_VST3SDK_DIR}/public.sdk/source/vst/vstbus.cpp
        ${DUSKSTUDIO_VST3SDK_DIR}/public.sdk/source/vst/vstcomponentbase.cpp
        ${DUSKSTUDIO_VST3SDK_DIR}/public.sdk/source/vst/vsteditcontroller.cpp
        ${DUSKSTUDIO_VST3SDK_DIR}/public.sdk/source/vst/vstparameters.cpp
        ${DUSKSTUDIO_VST3SDK_DIR}/public.sdk/source/vst/vstsinglecomponenteffect.cpp)
    target_link_libraries(dusk-studio-many-params-vst3-fixture PRIVATE dusk-vst3-hosting)
    target_compile_definitions(dusk-studio-many-params-vst3-fixture
        PRIVATE PROJECT_INCLUDES_VSTEDITCONTROLLER=1)
    get_target_property(DUSKSTUDIO_MANY_PARAMS_VST3_BUNDLE
        dusk-studio-many-params-vst3-fixture SMTG_PLUGIN_PACKAGE_PATH)

    smtg_add_vst3plugin(dusk-studio-render-probe-vst3-fixture
        fixtures/render_probe_vst3.cpp
        ${DUSKSTUDIO_VST3SDK_DIR}/public.sdk/source/common/pluginview.cpp
        ${DUSKSTUDIO_VST3SDK_DIR}/public.sdk/source/main/moduleinit.cpp
        ${DUSKSTUDIO_VST3SDK_DIR}/public.sdk/source/main/pluginfactory.cpp
        ${DUSKSTUDIO_VST3SDK_DIR}/public.sdk/source/vst/vstbus.cpp
        ${DUSKSTUDIO_VST3SDK_DIR}/public.sdk/source/vst/vstcomponentbase.cpp
        ${DUSKSTUDIO_VST3SDK_DIR}/public.sdk/source/vst/vsteditcontroller.cpp
        ${DUSKSTUDIO_VST3SDK_DIR}/public.sdk/source/vst/vstparameters.cpp
        ${DUSKSTUDIO_VST3SDK_DIR}/public.sdk/source/vst/vstsinglecomponenteffect.cpp)
    target_link_libraries(dusk-studio-render-probe-vst3-fixture PRIVATE dusk-vst3-hosting)
    target_compile_definitions(dusk-studio-render-probe-vst3-fixture
        PRIVATE PROJECT_INCLUDES_VSTEDITCONTROLLER=1)
    get_target_property(DUSKSTUDIO_RENDER_PROBE_VST3_BUNDLE
        dusk-studio-render-probe-vst3-fixture SMTG_PLUGIN_PACKAGE_PATH)
    set_property(SOURCE plugin_sandbox_realtime.cpp APPEND PROPERTY COMPILE_DEFINITIONS
        DUSKSTUDIO_RENDER_PROBE_VST3_FIXTURE_PATH="${DUSKSTUDIO_RENDER_PROBE_VST3_BUNDLE}")

    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        smtg_add_vst3plugin(dusk-studio-stale-window-vst3-fixture
            fixtures/stale_window_vst3.cpp
            ${DUSKSTUDIO_VST3SDK_DIR}/public.sdk/source/common/pluginview.cpp
            ${DUSKSTUDIO_VST3SDK_DIR}/public.sdk/source/main/moduleinit.cpp
            ${DUSKSTUDIO_VST3SDK_DIR}/public.sdk/source/main/pluginfactory.cpp
            ${DUSKSTUDIO_VST3SDK_DIR}/public.sdk/source/vst/vstbus.cpp
            ${DUSKSTUDIO_VST3SDK_DIR}/public.sdk/source/vst/vstcomponentbase.cpp
            ${DUSKSTUDIO_VST3SDK_DIR}/public.sdk/source/vst/vsteditcontroller.cpp
            ${DUSKSTUDIO_VST3SDK_DIR}/public.sdk/source/vst/vstparameters.cpp
            ${DUSKSTUDIO_VST3SDK_DIR}/public.sdk/source/vst/vstsinglecomponenteffect.cpp)
        target_link_libraries(dusk-studio-stale-window-vst3-fixture PRIVATE dusk-vst3-hosting X11)
        target_compile_definitions(dusk-studio-stale-window-vst3-fixture
            PRIVATE PROJECT_INCLUDES_VSTEDITCONTROLLER=1)
        get_target_property(DUSKSTUDIO_STALE_WINDOW_VST3_BUNDLE
            dusk-studio-stale-window-vst3-fixture SMTG_PLUGIN_PACKAGE_PATH)
        # Opens windows, so it runs on a private Xvfb from its own ctest entry
        # below and nowhere else.
        target_sources(dusk-studio-tests PRIVATE plugin_host_x_errors.cpp)
        target_link_libraries(dusk-studio-tests PRIVATE X11)
        set_property(SOURCE plugin_host_x_errors.cpp APPEND PROPERTY COMPILE_DEFINITIONS
            DUSKSTUDIO_STALE_WINDOW_VST3_FIXTURE_PATH="${DUSKSTUDIO_STALE_WINDOW_VST3_BUNDLE}")
        add_dependencies(dusk-studio-tests dusk-studio-stale-window-vst3-fixture)
        add_test(NAME plugin-host-x-errors
            COMMAND ${CMAKE_COMMAND} -E env DUSKSTUDIO_TEST_PRIVATE_DISPLAY=1
                DUSKSTUDIO_SELFTEST_TIMEOUT=120s
                ${CMAKE_SOURCE_DIR}/scripts/run-selftest-xvfb.sh
                $<TARGET_FILE:dusk-studio-tests> "[xvfb]")
        set_tests_properties(plugin-host-x-errors PROPERTIES RUN_SERIAL TRUE TIMEOUT 150)
    endif()

    if(MSVC)
        # The SDK compiles its plug-in targets with /Zi in Release. Under Ninja
        # a fixture's translation units then race for one vc140.pdb (C1041),
        # and sccache cannot cache /Zi objects. Embed the debug info instead.
        foreach(vst3Fixture
                dusk-studio-runtime-relayout-vst3-fixture
                dusk-studio-panic-probe-vst3-fixture
                dusk-studio-crash-state-vst3-fixture
                dusk-studio-split-state-vst3-fixture
                dusk-studio-state-probe-vst3-fixture
                dusk-studio-many-params-vst3-fixture
                dusk-studio-render-probe-vst3-fixture)
            get_target_property(DUSKSTUDIO_VST3_FIXTURE_OPTIONS ${vst3Fixture} COMPILE_OPTIONS)
            if(DUSKSTUDIO_VST3_FIXTURE_OPTIONS)
                list(TRANSFORM DUSKSTUDIO_VST3_FIXTURE_OPTIONS REPLACE "/Zi" "/Z7")
                set_target_properties(${vst3Fixture}
                    PROPERTIES COMPILE_OPTIONS "${DUSKSTUDIO_VST3_FIXTURE_OPTIONS}")
            endif()
            if(NOT CMAKE_CONFIGURATION_TYPES)
                # The SDK places the Windows bundle by looping over
                # CMAKE_CONFIGURATION_TYPES, so with a single-config generator the
                # module lands in VST3/ while SMTG_PLUGIN_PACKAGE_PATH, which the
                # tests load, still names the bundle. Put it where the tests look.
                get_target_property(DUSKSTUDIO_VST3_FIXTURE_BUNDLE
                    ${vst3Fixture} SMTG_PLUGIN_PACKAGE_PATH)
                get_target_property(DUSKSTUDIO_VST3_FIXTURE_CONTENTS
                    ${vst3Fixture} SMTG_PLUGIN_PACKAGE_CONTENTS)
                get_target_property(DUSKSTUDIO_VST3_FIXTURE_ARCH
                    ${vst3Fixture} SMTG_WIN_ARCHITECTURE_NAME)
                set_target_properties(${vst3Fixture}
                    PROPERTIES LIBRARY_OUTPUT_DIRECTORY
                        "${DUSKSTUDIO_VST3_FIXTURE_BUNDLE}/${DUSKSTUDIO_VST3_FIXTURE_CONTENTS}/${DUSKSTUDIO_VST3_FIXTURE_ARCH}")
            endif()
        endforeach()
    endif()

    target_sources(dusk-studio-tests PRIVATE
        vst3_bundle_load.cpp
        vst3_hostcontext_lifetime.cpp
        vst3_instance_process.cpp
        vst3_native_slot.cpp
        vst3_scanner.cpp
        vst3_standard_host_migration.cpp
        vst3_state_revision.cpp
        ${CMAKE_SOURCE_DIR}/src/engine/vst3/Vst3Bundle.cpp
        ${CMAKE_SOURCE_DIR}/src/engine/vst3/Vst3HostContext.cpp
        ${CMAKE_SOURCE_DIR}/src/engine/vst3/Vst3Instance.cpp
        ${CMAKE_SOURCE_DIR}/src/engine/vst3/Vst3Scanner.cpp)
    target_link_libraries(dusk-studio-tests PRIVATE dusk-vst3-hosting)
    target_compile_definitions(dusk-studio-tests PRIVATE
        DUSKSTUDIO_HAS_NATIVE_VST3=1
        DUSKSTUDIO_RUNTIME_RELAYOUT_VST3_FIXTURE_PATH="${DUSKSTUDIO_RUNTIME_RELAYOUT_VST3_BUNDLE}"
        DUSKSTUDIO_PANIC_PROBE_VST3_FIXTURE_PATH="${DUSKSTUDIO_PANIC_PROBE_VST3_BUNDLE}"
        DUSKSTUDIO_SPLIT_STATE_VST3_FIXTURE_PATH="${DUSKSTUDIO_SPLIT_STATE_VST3_BUNDLE}"
        DUSKSTUDIO_STATE_PROBE_VST3_FIXTURE_PATH="${DUSKSTUDIO_STATE_PROBE_VST3_BUNDLE}")
    set_property(SOURCE vst3_state_revision.cpp APPEND PROPERTY COMPILE_DEFINITIONS
        DUSKSTUDIO_MANY_PARAMS_VST3_FIXTURE_PATH="${DUSKSTUDIO_MANY_PARAMS_VST3_BUNDLE}")
    add_dependencies(dusk-studio-tests
        dusk-studio-runtime-relayout-vst3-fixture
        dusk-studio-panic-probe-vst3-fixture
        dusk-studio-crash-state-vst3-fixture
        dusk-studio-split-state-vst3-fixture
        dusk-studio-state-probe-vst3-fixture
        dusk-studio-many-params-vst3-fixture
        dusk-studio-render-probe-vst3-fixture)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        target_sources(dusk-studio-tests PRIVATE vst3_hostcontext_runloop.cpp)
    endif()
endif()

# Native Audio Unit host — macOS registry/component API.
if(DUSKSTUDIO_NATIVE_AU)
    target_sources(dusk-studio-tests PRIVATE
        au_native.cpp
        ${CMAKE_SOURCE_DIR}/src/engine/au/AuBundle.cpp
        ${CMAKE_SOURCE_DIR}/src/engine/au/AuHost.cpp
        ${CMAKE_SOURCE_DIR}/src/engine/au/AuInstance.cpp
        ${CMAKE_SOURCE_DIR}/src/engine/au/AuScanner.cpp)
    target_link_libraries(dusk-studio-tests PRIVATE
        ${DUSKSTUDIO_AUDIOTOOLBOX_FRAMEWORK}
        ${DUSKSTUDIO_AUDIOUNIT_FRAMEWORK})
    target_compile_definitions(dusk-studio-tests PRIVATE DUSKSTUDIO_HAS_NATIVE_AU=1)
endif()

target_link_libraries(dusk-studio-tests PRIVATE
    Catch2::Catch2
    ${CMAKE_DL_LIBS}   # dl: ClapBundle dlopen
    juce::juce_audio_basics
    juce::juce_audio_formats
    juce::juce_audio_processors
    # juce_data_structures brings in juce::ValueTree, which carries the
    # multisample state blob.
    juce::juce_data_structures
    juce::juce_core
    juce::juce_dsp
    juce::juce_graphics
    juce::juce_recommended_config_flags
    juce::juce_recommended_warning_flags)

# Multisample tests need sfizz_static + the DUSKSTUDIO_HAS_MULTISAMPLE
# define for the same gating the main app uses. Skip when sfizz isn't
# vendored (the multisample sources are then a no-op too).
if(TARGET sfizz_static)
    target_sources(dusk-studio-tests PRIVATE
        aria_bank_selection.cpp
        aria_gui_parse.cpp
        multisample_resolved_path.cpp
        multisample_loader.cpp
        ${CMAKE_SOURCE_DIR}/src/engine/multisample/AriaBank.cpp
        ${CMAKE_SOURCE_DIR}/src/engine/multisample/AriaGui.cpp
        ${CMAKE_SOURCE_DIR}/src/engine/multisample/MultisampleLoader.cpp)
    target_link_libraries(dusk-studio-tests PRIVATE sfizz::static sfizz::pugixml)
    target_compile_definitions(dusk-studio-tests PRIVATE DUSKSTUDIO_HAS_MULTISAMPLE=1)
endif()

# Cross-platform single-instance ownership and handoff. The test-only
# dispatcher exercises transport delivery without depending on a GUI event
# loop on the headless macOS runner.
if (UNIX OR WIN32)
    target_sources(dusk-studio-tests PRIVATE
        single_instance_socket_lifecycle.cpp
        ${CMAKE_SOURCE_DIR}/src/util/SingleInstance.cpp)
    target_compile_definitions(dusk-studio-tests PRIVATE
        DUSKSTUDIO_SINGLE_INSTANCE_TESTING=1)
endif()

# IPC round-trip regression — Linux + Windows + macOS 11+. The test
# spawns the dusk-studio-plugin-host child in --ipc-stub mode, so we
# hard-depend on that target being built first. DUSKSTUDIO_PLUGIN_HOST_PATH
# is resolved via a generator expression so it points to wherever CMake
# actually puts the binary in the current build configuration.
set(_duskstudio_ipc_test_enabled FALSE)
if (UNIX AND NOT APPLE)
    set(_duskstudio_ipc_test_enabled TRUE)
    set(_duskstudio_ipc_test_sources
        ${CMAKE_SOURCE_DIR}/src/engine/ipc/platform/IpcChannel_Linux.cpp
        ${CMAKE_SOURCE_DIR}/src/engine/ipc/platform/IpcProcess_Linux.cpp
        ${CMAKE_SOURCE_DIR}/src/engine/ipc/platform/IpcShm_Linux.cpp
        ${CMAKE_SOURCE_DIR}/src/engine/ipc/platform/IpcSync_Linux.cpp)
elseif (WIN32)
    set(_duskstudio_ipc_test_enabled TRUE)
    set(_duskstudio_ipc_test_sources
        ${CMAKE_SOURCE_DIR}/src/engine/ipc/platform/IpcChannel_Windows.cpp
        ${CMAKE_SOURCE_DIR}/src/engine/ipc/platform/IpcProcess_Windows.cpp
        ${CMAKE_SOURCE_DIR}/src/engine/ipc/platform/IpcShm_Windows.cpp
        ${CMAKE_SOURCE_DIR}/src/engine/ipc/platform/IpcSync_Windows.cpp)
elseif (APPLE)
    set(_duskstudio_ipc_test_enabled TRUE)
    set(_duskstudio_ipc_test_sources
        ${CMAKE_SOURCE_DIR}/src/engine/ipc/platform/IpcChannel_Mac.cpp
        ${CMAKE_SOURCE_DIR}/src/engine/ipc/platform/IpcProcess_Mac.cpp
        ${CMAKE_SOURCE_DIR}/src/engine/ipc/platform/IpcShm_Mac.cpp
        ${CMAKE_SOURCE_DIR}/src/engine/ipc/platform/IpcSync_Mac.cpp)
endif()
if (_duskstudio_ipc_test_enabled)
    if (UNIX)
        target_sources(dusk-studio-tests PRIVATE ipc_channel_peer_close.cpp)
    endif()
    # Each child's TMPDIR is a folder of its own on Linux only.
    if (UNIX AND NOT APPLE)
        target_sources(dusk-studio-tests PRIVATE plugin_child_temp.cpp)
    endif()
    target_sources(dusk-studio-tests PRIVATE
        ipc_stub_round_trip.cpp
        ipc_prepare_without_plugin.cpp
        plugin_sandbox_realtime.cpp
        plugin_sandbox_state.cpp
        ${CMAKE_SOURCE_DIR}/src/engine/ipc/RemotePluginConnection.cpp
        ${_duskstudio_ipc_test_sources})
    # The parent pipe endpoint uses overlapped I/O on Windows, so the reader's
    # pending read and the caller's control write can progress concurrently.
    target_sources(dusk-studio-tests PRIVATE
        ipc_control_reply.cpp
        ipc_worker_park.cpp)
    target_compile_definitions(dusk-studio-tests PRIVATE
        DUSKSTUDIO_HAS_OOP_PLUGINS=1
        DUSKSTUDIO_PLUGIN_HOST_PATH="$<TARGET_FILE:dusk-studio-plugin-host>")
    add_dependencies(dusk-studio-tests dusk-studio-plugin-host)
endif()

target_compile_definitions(dusk-studio-tests PRIVATE
    DUSKSTUDIO_TESTS=1
    DUSKSTUDIO_SFZ_LICENSE_FIXTURES=\"${CMAKE_CURRENT_SOURCE_DIR}/fixtures/licenses\")

# Donor DSP tests, gated on the donor being available. Mirrors the main app's
# DUSK_PLUGINS_PATH wiring exactly so the tests link against the same DSP code
# paths the strips, buses and master use.
if(DUSK_PLUGINS_PATH)
    target_sources(dusk-studio-tests PRIVATE
        multi_comp_stage.cpp
        multi_comp_auto_makeup.cpp
        comp_editor_host.cpp
        ${CMAKE_SOURCE_DIR}/src/ui/imgui/CompEditorHost.cpp
        comp_stage_strips.cpp
        sidechain_strips.cpp
        comp_rest_release.cpp
        comp_donor_guards.cpp
        tape_core_regression.cpp
        bus_strip.cpp
        channel_strip_signal_order.cpp
        channel_strip_tape_return.cpp
        channel_strip_printed_takes.cpp
        mastering_chain.cpp
        mastering_digital_eq.cpp
        # The mastering stage's native panels draw the chain through the widget kit, so
        # their headless suite needs the kit as well as the donor DSP this block gates.
        $<$<BOOL:${DUSKSTUDIO_DAF_WIDGETS_SOURCE_DIR}>:imgui_mastering_views.cpp>
        $<$<BOOL:${DUSKSTUDIO_DAF_WIDGETS_SOURCE_DIR}>:imgui_builtin_unit_view.cpp>
        $<$<BOOL:${DUSKSTUDIO_DAF_WIDGETS_SOURCE_DIR}>:imgui_builtin_lane_view.cpp>
        $<$<BOOL:${DUSKSTUDIO_DAF_WIDGETS_SOURCE_DIR}>:${CMAKE_SOURCE_DIR}/src/ui/imgui/BuiltinLaneView.cpp>
        $<$<BOOL:${DUSKSTUDIO_DAF_WIDGETS_SOURCE_DIR}>:${CMAKE_SOURCE_DIR}/src/ui/imgui/BuiltinUnitView.cpp>
        $<$<BOOL:${DUSKSTUDIO_DAF_WIDGETS_SOURCE_DIR}>:${CMAKE_SOURCE_DIR}/src/ui/imgui/MasteringCompView.cpp>
        $<$<BOOL:${DUSKSTUDIO_DAF_WIDGETS_SOURCE_DIR}>:${CMAKE_SOURCE_DIR}/src/ui/imgui/MasteringEqView.cpp>
        $<$<BOOL:${DUSKSTUDIO_DAF_WIDGETS_SOURCE_DIR}>:${CMAKE_SOURCE_DIR}/src/ui/imgui/MasteringLimiterView.cpp>
        $<$<BOOL:${DUSKSTUDIO_DAF_WIDGETS_SOURCE_DIR}>:${CMAKE_SOURCE_DIR}/src/ui/imgui/MasteringPhaseView.cpp>
        dsp_stereo_oversampler.cpp
        oversampling_fanout.cpp
        console_saturation.cpp
        eq_core_regression.cpp
        eq_nyquist_response.cpp
        session_eq_dial_migration.cpp
        eq_knob_travel.cpp
        tube_multiq_ab.cpp
        smoke_brickwall_limiter.cpp
        dsp_loudness_meter.cpp
        master_tape_alignment.cpp
        master_tape_session.cpp
        master_strip_chain.cpp
        ${CMAKE_SOURCE_DIR}/src/dsp/ChannelDigitalEq.cpp
        ${CMAKE_SOURCE_DIR}/src/dsp/MasterBus.cpp
        ${CMAKE_SOURCE_DIR}/src/dsp/MasterTape.cpp
        ${CMAKE_SOURCE_DIR}/src/dsp/MultiCompStage.cpp
        ${CMAKE_SOURCE_DIR}/src/dsp/MultibandCompPresets.cpp
        ${CMAKE_SOURCE_DIR}/src/dsp/BrickwallLimiter.cpp
        ${CMAKE_SOURCE_DIR}/src/dsp/BusStrip.cpp
        ${CMAKE_SOURCE_DIR}/src/dsp/MasteringChain.cpp
        ${CMAKE_SOURCE_DIR}/src/dsp/MasteringDigitalEq.cpp
        ${CMAKE_SOURCE_DIR}/src/dsp/LoudnessMeter.cpp
        "${DUSKSTUDIO_DONOR_DSP_DIR}/FourKEQDSP.cpp")

    # eq_knob_travel.cpp reads 4K EQ 2's parameter defaults; only that file
    # sees the plug-in's directory.
    set_source_files_properties(eq_knob_travel.cpp PROPERTIES
        INCLUDE_DIRECTORIES "${DUSK_PLUGINS_PATH}/plugins/4k-eq/daf-plugin")

    # The master tape is the Tape Machine 2 built-in, which also carries the
    # tape core tape_core_regression.cpp measures. The strips, buses and
    # master compress through the Multi-Comp 2 built-in.
    target_link_libraries(dusk-studio-tests PRIVATE
        dusk_multi_q_digital_dsp
        dusk_daf_tape_machine_2
        dusk_daf_multi_comp_2)

    target_include_directories(dusk-studio-tests SYSTEM PRIVATE
        "${DUSKSTUDIO_DONOR_SHARED_DIR}"
        "${DUSK_PLUGINS_PATH}/plugins/shared/AnalogEmulation"
        "${DUSK_PLUGINS_PATH}/plugins/multi-q"
        # Multi-Comp 2's framework-free core, which comp_donor_guards.cpp
        # holds the session's copied tables to.
        "${DUSK_PLUGINS_PATH}/plugins/multi-comp"
        "${DUSKSTUDIO_DONOR_DSP_DIR}"
        "${DUSK_PLUGINS_PATH}/plugins/TapeMachine")

    target_compile_definitions(dusk-studio-tests PRIVATE DUSKSTUDIO_HAS_DUSK_DSP=1)
endif()

# The native path-opening regression runs even without LAME; encoding coverage
# is enabled when libmp3lame is available (the app build's detection).
target_sources(dusk-studio-tests PRIVATE
    lame_mp3_writer.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/engine/LameMp3Writer.cpp)
if(DUSKSTUDIO_HAS_LAME)
    target_link_libraries(dusk-studio-tests PRIVATE dusk_lame)
endif()

target_sources(dusk-studio-tests PRIVATE accessibility_bridge.cpp)
target_link_libraries(dusk-studio-tests PRIVATE dusk_a11y)

if(DUSKSTUDIO_WITH_ACCESSKIT)
    target_sources(dusk-studio-tests PRIVATE accesskit_link.cpp)
    target_link_libraries(dusk-studio-tests PRIVATE dusk_accesskit)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        # The tests the AT-SPI patches add to the crates they change
        # (cmake/accesskit-*.patch); the first run compiles those crates.
        add_test(NAME accesskit-patched-crates COMMAND ${DUSKSTUDIO_ACCESSKIT_CRATE_TESTS})
        set_tests_properties(accesskit-patched-crates PROPERTIES TIMEOUT 900)
    endif()
endif()

list(APPEND CMAKE_MODULE_PATH ${catch2_SOURCE_DIR}/extras)
include(Catch)
if(TARGET dusk-alsa-output-tests)
    catch_discover_tests(dusk-alsa-output-tests)
endif()
# The environment-gated ALSA-seq loopback tests SKIP() on headless CI. Run in
# isolation (catch_discover_tests filters each case by exact name) a skip-only
# Catch2 run exits 4, which ctest scores as a failure. --allow-running-no-tests
# (Catch2 >= 3.0.1; v3.5.4 is pinned above) makes an all-skipped run exit 0
# while a real failure still returns its assertion count. Scope it to the [alsa]
# tag so an unmatched/stale filter on any other test still fails.
#
# They also run serially. Each loopback case opens a bridge client under the
# same name, and the identifiers the seam hands out are built from those names,
# with an enumeration-order ordinal to tell duplicates apart. Two cases at once
# are therefore two bridges a case cannot tell apart: one resolves a port
# belonging to the other process, and the hot-plug cases count the other's
# clients arriving as a change.
catch_discover_tests(dusk-studio-tests
    TEST_SPEC "[alsa]"
    EXTRA_ARGS --allow-running-no-tests
    PROPERTIES RUN_SERIAL TRUE)
# [host-limits] cases need realtime scheduling or mlockall, which a CI runner's
# rlimits may refuse; they SKIP() there, so the same flag keeps that a pass.
catch_discover_tests(dusk-studio-tests
    TEST_SPEC "[host-limits]"
    EXTRA_ARGS --allow-running-no-tests)
# Capacity cases run with a private tmpfs in sfz-disk-full; ordinary discovery
# must also accept their fixture-dependent skip.
catch_discover_tests(dusk-studio-tests
    TEST_SPEC "[sfz-disk-full],[sfz-service-disk-full],[sfz-location-disk-full],[sfz-store-disk-full]"
    EXTRA_ARGS --allow-running-no-tests
    PROPERTIES RUN_SERIAL TRUE)
# Case-distinct names, links and concurrent truncation may be unavailable. Isolate skips so Catch2
# cannot rerun shared rejection assertions without a fixture section.
# Keep only fatal setup assertions before SKIP: the regex overrides exit status.
catch_discover_tests(dusk-studio-tests
    TEST_SPEC "[sfz-filesystem-fixture]"
    EXTRA_ARGS --allow-running-no-tests
    PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:")
# Normalization-insensitive lookup is available on HFS+ and APFS, not every test filesystem.
catch_discover_tests(dusk-studio-tests
    TEST_SPEC "[normalization-fixture]"
    EXTRA_ARGS --allow-running-no-tests
    PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:")
# File permissions stop no read by root, so a case that needs them skips there.
catch_discover_tests(dusk-studio-tests
    TEST_SPEC "[permission-fixture]"
    EXTRA_ARGS --allow-running-no-tests
    PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:")
# A sandbox child takes realtime scheduling only where RLIMIT_RTPRIO lets it, and
# a CI runner's does not, so a case that needs it skips there. It starts a
# plug-in host, so it runs serially like the [ipc] cases.
catch_discover_tests(dusk-studio-tests
    TEST_SPEC "[realtime-fixture]"
    EXTRA_ARGS --allow-running-no-tests
    PROPERTIES RUN_SERIAL TRUE SKIP_REGULAR_EXPRESSION "SKIPPED:")
catch_discover_tests(dusk-studio-tests
    TEST_SPEC "~[alsa]~[ipc]~[host-limits]~[sfz-disk-full]~[sfz-location-disk-full]~[sfz-store-disk-full]~[sfz-filesystem-fixture]~[normalization-fixture]~[permission-fixture]~[realtime-fixture]")
# [ipc] cases start plug-in hosts and assert on bounded response times. Run
# them serially so other cases cannot starve their control threads.
catch_discover_tests(dusk-studio-tests
    TEST_SPEC "[ipc]~[scan-grandchild-fixture]~[sfz-shutdown]~[sfz-service-disk-full]~[xvfb]~[realtime-fixture]"
    PROPERTIES RUN_SERIAL TRUE)
catch_discover_tests(dusk-studio-tests
    TEST_SPEC "[sfz-shutdown]"
    PROPERTIES RUN_SERIAL TRUE TIMEOUT 30)

if(APPLE)
    target_link_libraries(dusk-studio-tests PRIVATE dusk-coremidi "-framework CoreAudio")
    add_executable(dusk-coremidi-tests core_midi_backend.mm
        ${CMAKE_SOURCE_DIR}/src/foundation/ThreadName.cpp)
    set_target_properties(dusk-coremidi-tests PROPERTIES OBJCXX_STANDARD 17 OBJCXX_STANDARD_REQUIRED ON)
    target_compile_options(dusk-coremidi-tests PRIVATE -Wall -Wextra -Wpedantic -fblocks)
    target_link_libraries(dusk-coremidi-tests PRIVATE dusk-coremidi Catch2::Catch2WithMain)
    add_dependencies(dusk-studio-tests dusk-coremidi-tests)

    option(DUSKSTUDIO_TEST_COREMIDI_VIRTUAL "Run CoreMIDI tests that create temporary virtual endpoints" OFF)
    if(DUSKSTUDIO_TEST_COREMIDI_VIRTUAL)
        add_test(NAME coremidi-virtual-endpoints COMMAND dusk-coremidi-tests)
        set_tests_properties(coremidi-virtual-endpoints PROPERTIES TIMEOUT 45 RUN_SERIAL TRUE)
    endif()
endif()

add_test(NAME windows-vblank-guard-contract
    COMMAND "${CMAKE_COMMAND}" "-DREPO_ROOT=${CMAKE_SOURCE_DIR}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/windows_vblank_guard.cmake")

# Exercise the real release-version insertion script against an isolated fixture,
# and pin the private-release fan-in and single-publisher contract. The release
# script is Unix-only.
if(UNIX)
    find_program(DUSKSTUDIO_BASH_EXECUTABLE bash)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND DUSKSTUDIO_BASH_EXECUTABLE)
        add_test(NAME sfz-disk-full
            COMMAND "${DUSKSTUDIO_BASH_EXECUTABLE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/sfz_disk_full.sh"
                    "$<TARGET_FILE:dusk-studio-tests>")
        set_tests_properties(sfz-disk-full PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30)
    endif()
    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(DUSKSTUDIO_BASH_EXECUTABLE AND Python3_Interpreter_FOUND)
        add_test(NAME package-contents-checker
            COMMAND "${DUSKSTUDIO_BASH_EXECUTABLE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/package_contents.sh"
                    "${CMAKE_SOURCE_DIR}"
                    "${CMAKE_COMMAND}")
        if(NOT APPLE)
            add_test(NAME install-linux
                COMMAND "${DUSKSTUDIO_BASH_EXECUTABLE}"
                        "${CMAKE_CURRENT_SOURCE_DIR}/install_linux.sh"
                        "${CMAKE_SOURCE_DIR}")
            add_test(NAME regression-runner-contract
                COMMAND "${Python3_EXECUTABLE}"
                        "${CMAKE_CURRENT_SOURCE_DIR}/regress_orchestration.py"
                        "${CMAKE_SOURCE_DIR}")
            set_tests_properties(regression-runner-contract PROPERTIES TIMEOUT 240)
        endif()
        add_test(NAME release-mechanics-contract
            COMMAND "${DUSKSTUDIO_BASH_EXECUTABLE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/release_mechanics.sh"
                    "${CMAKE_SOURCE_DIR}"
                    "${Python3_EXECUTABLE}")
    else()
        message(WARNING "release-mechanics contract test skipped: bash or python3 not found")
    endif()
endif()

# Every behaviour MANUAL.md documents has a row in manual_coverage.tsv naming
# the test that proves it, or why nothing automated can. Python only, so it
# runs on every platform.
find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND)
    add_test(NAME cross-platform-validator-contract
        COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/validate_cross_platform.py")
    set_tests_properties(cross-platform-validator-contract PROPERTIES TIMEOUT 300)
    add_test(NAME macos-bundle-contract
        COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/macos_bundle.py")
    set_tests_properties(macos-bundle-contract PROPERTIES TIMEOUT 30)
    add_test(NAME manual-coverage-contract
        COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/manual_coverage.py"
                "${CMAKE_SOURCE_DIR}")
    add_test(NAME manual-coverage-checker
        COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/manual_coverage.py"
                --self-test)
    add_test(NAME msvc-hazards-checker
        COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_SOURCE_DIR}/tools/msvc-hazards.py"
                --self-test)
    add_test(NAME gui-parts-contract
        COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/gui_parts.py"
                "${CMAKE_SOURCE_DIR}")
    set_tests_properties(gui-parts-contract PROPERTIES TIMEOUT 120)
    # update-patrons.py writes its credentials file with os.fchmod, which the
    # maintainer machines have and Windows Python does not.
    if(NOT WIN32)
        add_test(NAME patreon-token-contract
            COMMAND "${Python3_EXECUTABLE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/patreon_tokens.py"
                    "${CMAKE_SOURCE_DIR}")
        set_tests_properties(patreon-token-contract PROPERTIES TIMEOUT 30)
    endif()
else()
    message(WARNING "manual coverage contract skipped: python3 not found")
endif()

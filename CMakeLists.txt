cmake_minimum_required(VERSION 3.16)
project(xplay VERSION 0.1.0 LANGUAGES C CXX)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_C_STANDARD 99)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

# ---------------------------------------------------------------------------
# Vendored dependencies (source copies, no system libraries)
# ---------------------------------------------------------------------------

add_library(xplay_miniaudio STATIC src/miniaudio_impl.c)
target_include_directories(xplay_miniaudio PUBLIC third_party/miniaudio)
if(UNIX AND NOT APPLE)
  target_link_libraries(xplay_miniaudio PUBLIC ${CMAKE_DL_LIBS} pthread m)
elseif(APPLE)
  target_link_libraries(xplay_miniaudio PUBLIC
    "-framework CoreFoundation" "-framework CoreAudio" "-framework AudioToolbox")
elseif(WIN32)
  target_link_libraries(xplay_miniaudio PUBLIC ole32)
endif()

add_library(ogg STATIC
  third_party/ogg/src/bitwise.c
  third_party/ogg/src/framing.c)
target_include_directories(ogg PUBLIC third_party/ogg/include)

set(XPLAY_VORBIS_SOURCES
  third_party/vorbis/lib/mdct.c
  third_party/vorbis/lib/smallft.c
  third_party/vorbis/lib/block.c
  third_party/vorbis/lib/envelope.c
  third_party/vorbis/lib/window.c
  third_party/vorbis/lib/lsp.c
  third_party/vorbis/lib/lpc.c
  third_party/vorbis/lib/analysis.c
  third_party/vorbis/lib/synthesis.c
  third_party/vorbis/lib/psy.c
  third_party/vorbis/lib/info.c
  third_party/vorbis/lib/floor1.c
  third_party/vorbis/lib/floor0.c
  third_party/vorbis/lib/res0.c
  third_party/vorbis/lib/mapping0.c
  third_party/vorbis/lib/registry.c
  third_party/vorbis/lib/codebook.c
  third_party/vorbis/lib/sharedbook.c
  third_party/vorbis/lib/lookup.c
  third_party/vorbis/lib/bitrate.c)
add_library(vorbis STATIC ${XPLAY_VORBIS_SOURCES})
target_include_directories(vorbis
  PUBLIC third_party/vorbis/include
  PRIVATE third_party/vorbis/lib)
target_link_libraries(vorbis PUBLIC ogg)
if(MSVC)
  target_compile_definitions(vorbis PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()

set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(OPUS_BUILD_SHARED_LIBRARY OFF CACHE BOOL "" FORCE)
set(OPUS_BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(OPUS_BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
set(OPUS_INSTALL_PKG_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
set(OPUS_INSTALL_CMAKE_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(XPLAY_DAV1D_SOURCES
  third_party/dav1d/src/cdf.c
  third_party/dav1d/src/cpu.c
  third_party/dav1d/src/ctx.c
  third_party/dav1d/src/data.c
  third_party/dav1d/src/decode.c
  third_party/dav1d/src/dequant_tables.c
  third_party/dav1d/src/getbits.c
  third_party/dav1d/src/intra_edge.c
  third_party/dav1d/src/itx_1d.c
  third_party/dav1d/src/lf_mask.c
  third_party/dav1d/src/lib.c
  third_party/dav1d/src/log.c
  third_party/dav1d/src/mem.c
  third_party/dav1d/src/msac.c
  third_party/dav1d/src/obu.c
  third_party/dav1d/src/pal.c
  third_party/dav1d/src/picture.c
  third_party/dav1d/src/qm.c
  third_party/dav1d/src/ref.c
  third_party/dav1d/src/refmvs.c
  third_party/dav1d/src/scan.c
  third_party/dav1d/src/tables.c
  third_party/dav1d/src/thread_task.c
  third_party/dav1d/src/warpmv.c
  third_party/dav1d/src/wedge.c
  third_party/dav1d/src/cdef_apply_tmpl.c
  third_party/dav1d/src/cdef_tmpl.c
  third_party/dav1d/src/fg_apply_tmpl.c
  third_party/dav1d/src/filmgrain_tmpl.c
  third_party/dav1d/src/ipred_prepare_tmpl.c
  third_party/dav1d/src/ipred_tmpl.c
  third_party/dav1d/src/itx_tmpl.c
  third_party/dav1d/src/lf_apply_tmpl.c
  third_party/dav1d/src/loopfilter_tmpl.c
  third_party/dav1d/src/looprestoration_tmpl.c
  third_party/dav1d/src/lr_apply_tmpl.c
  third_party/dav1d/src/mc_tmpl.c
  third_party/dav1d/src/recon_tmpl.c)
add_library(dav1d STATIC ${XPLAY_DAV1D_SOURCES})
if(WIN32)
  target_sources(dav1d PRIVATE third_party/dav1d/src/win32/thread.c)
endif()
target_include_directories(dav1d
  PUBLIC third_party/dav1d/include
  PRIVATE third_party/dav1d third_party/dav1d/src)
target_compile_definitions(dav1d PRIVATE BITDEPTH=8)
target_compile_features(dav1d PRIVATE c_std_11)
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(dav1d PRIVATE -Wno-incompatible-pointer-types)
endif()
if(UNIX AND NOT APPLE)
  target_link_libraries(dav1d PUBLIC pthread m)
elseif(APPLE)
  target_link_libraries(dav1d PUBLIC m)
endif()
if(MSVC)
  target_compile_definitions(dav1d PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()

add_subdirectory(third_party/opus EXCLUDE_FROM_ALL)

set(XPLAY_OPENH264_COMMON_SOURCES
  third_party/openh264/codec/common/src/common_tables.cpp
  third_party/openh264/codec/common/src/copy_mb.cpp
  third_party/openh264/codec/common/src/cpu.cpp
  third_party/openh264/codec/common/src/crt_util_safe_x.cpp
  third_party/openh264/codec/common/src/deblocking_common.cpp
  third_party/openh264/codec/common/src/expand_pic.cpp
  third_party/openh264/codec/common/src/intra_pred_common.cpp
  third_party/openh264/codec/common/src/mc.cpp
  third_party/openh264/codec/common/src/memory_align.cpp
  third_party/openh264/codec/common/src/sad_common.cpp
  third_party/openh264/codec/common/src/utils.cpp
  third_party/openh264/codec/common/src/welsCodecTrace.cpp
  third_party/openh264/codec/common/src/WelsTaskThread.cpp
  third_party/openh264/codec/common/src/WelsThread.cpp
  third_party/openh264/codec/common/src/WelsThreadLib.cpp
  third_party/openh264/codec/common/src/WelsThreadPool.cpp)
set(XPLAY_OPENH264_DECODER_SOURCES
  third_party/openh264/codec/decoder/core/src/au_parser.cpp
  third_party/openh264/codec/decoder/core/src/bit_stream.cpp
  third_party/openh264/codec/decoder/core/src/cabac_decoder.cpp
  third_party/openh264/codec/decoder/core/src/deblocking.cpp
  third_party/openh264/codec/decoder/core/src/decode_mb_aux.cpp
  third_party/openh264/codec/decoder/core/src/decode_slice.cpp
  third_party/openh264/codec/decoder/core/src/decoder.cpp
  third_party/openh264/codec/decoder/core/src/decoder_core.cpp
  third_party/openh264/codec/decoder/core/src/decoder_data_tables.cpp
  third_party/openh264/codec/decoder/core/src/error_concealment.cpp
  third_party/openh264/codec/decoder/core/src/fmo.cpp
  third_party/openh264/codec/decoder/core/src/get_intra_predictor.cpp
  third_party/openh264/codec/decoder/core/src/manage_dec_ref.cpp
  third_party/openh264/codec/decoder/core/src/memmgr_nal_unit.cpp
  third_party/openh264/codec/decoder/core/src/mv_pred.cpp
  third_party/openh264/codec/decoder/core/src/parse_mb_syn_cabac.cpp
  third_party/openh264/codec/decoder/core/src/parse_mb_syn_cavlc.cpp
  third_party/openh264/codec/decoder/core/src/pic_queue.cpp
  third_party/openh264/codec/decoder/core/src/rec_mb.cpp
  third_party/openh264/codec/decoder/core/src/wels_decoder_thread.cpp
  third_party/openh264/codec/decoder/plus/src/welsDecoderExt.cpp)
add_library(openh264 STATIC ${XPLAY_OPENH264_COMMON_SOURCES} ${XPLAY_OPENH264_DECODER_SOURCES})
target_include_directories(openh264 PUBLIC
  third_party/openh264/codec/api/wels
  third_party/openh264/codec/common/inc
  PRIVATE
  third_party/openh264/codec/decoder/core/inc
  third_party/openh264/codec/decoder/plus/inc)
if(MSVC)
  target_compile_definitions(openh264 PRIVATE _CRT_SECURE_NO_WARNINGS)
  target_compile_options(openh264 PRIVATE /wd4244 /wd4100 /wd4189 /wd4456 /wd4457 /wd4458)
endif()

add_library(audiohero_aac STATIC
  third_party/audiohero/src/ahaac_decode.c
  third_party/audiohero/src/ahaac_tables.c)
target_include_directories(audiohero_aac PUBLIC third_party/audiohero/include)
target_compile_features(audiohero_aac PRIVATE c_std_11)
if(MSVC)
  target_compile_definitions(audiohero_aac PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()


set(XPLAY_VPX_SOURCES
  third_party/vpx/vp8/common/alloccommon.c
  third_party/vpx/vp8/common/blockd.c
  third_party/vpx/vp8/common/dequantize.c
  third_party/vpx/vp8/common/entropy.c
  third_party/vpx/vp8/common/entropymode.c
  third_party/vpx/vp8/common/entropymv.c
  third_party/vpx/vp8/common/extend.c
  third_party/vpx/vp8/common/filter.c
  third_party/vpx/vp8/common/findnearmv.c
  third_party/vpx/vp8/common/generic/systemdependent.c
  third_party/vpx/vp8/common/idct_blk.c
  third_party/vpx/vp8/common/idctllm.c
  third_party/vpx/vp8/common/loopfilter_filters.c
  third_party/vpx/vp8/common/mbpitch.c
  third_party/vpx/vp8/common/modecont.c
  third_party/vpx/vp8/common/quant_common.c
  third_party/vpx/vp8/common/reconinter.c
  third_party/vpx/vp8/common/reconintra4x4.c
  third_party/vpx/vp8/common/reconintra.c
  third_party/vpx/vp8/common/rtcd.c
  third_party/vpx/vp8/common/setupintrarecon.c
  third_party/vpx/vp8/common/swapyv12buffer.c
  third_party/vpx/vp8/common/treecoder.c
  third_party/vpx/vp8/common/vp8_loopfilter.c
  third_party/vpx/vp8/decoder/dboolhuff.c
  third_party/vpx/vp8/decoder/decodeframe.c
  third_party/vpx/vp8/decoder/decodemv.c
  third_party/vpx/vp8/decoder/detokenize.c
  third_party/vpx/vp8/decoder/onyxd_if.c
  third_party/vpx/vp8/vp8_dx_iface.c
  third_party/vpx/vp9/common/vp9_alloccommon.c
  third_party/vpx/vp9/common/vp9_blockd.c
  third_party/vpx/vp9/common/vp9_common_data.c
  third_party/vpx/vp9/common/vp9_entropy.c
  third_party/vpx/vp9/common/vp9_entropymode.c
  third_party/vpx/vp9/common/vp9_entropymv.c
  third_party/vpx/vp9/common/vp9_filter.c
  third_party/vpx/vp9/common/vp9_frame_buffers.c
  third_party/vpx/vp9/common/vp9_idct.c
  third_party/vpx/vp9/common/vp9_loopfilter.c
  third_party/vpx/vp9/common/vp9_mvref_common.c
  third_party/vpx/vp9/common/vp9_pred_common.c
  third_party/vpx/vp9/common/vp9_quant_common.c
  third_party/vpx/vp9/common/vp9_reconinter.c
  third_party/vpx/vp9/common/vp9_reconintra.c
  third_party/vpx/vp9/common/vp9_rtcd.c
  third_party/vpx/vp9/common/vp9_scale.c
  third_party/vpx/vp9/common/vp9_scan.c
  third_party/vpx/vp9/common/vp9_seg_common.c
  third_party/vpx/vp9/common/vp9_thread_common.c
  third_party/vpx/vp9/common/vp9_tile_common.c
  third_party/vpx/vp9/decoder/vp9_decodeframe.c
  third_party/vpx/vp9/decoder/vp9_decodemv.c
  third_party/vpx/vp9/decoder/vp9_decoder.c
  third_party/vpx/vp9/decoder/vp9_detokenize.c
  third_party/vpx/vp9/decoder/vp9_dsubexp.c
  third_party/vpx/vp9/decoder/vp9_job_queue.c
  third_party/vpx/vp9/vp9_dx_iface.c
  third_party/vpx/vp9/vp9_iface_common.c
  third_party/vpx/vpx_dsp/bitreader_buffer.c
  third_party/vpx/vpx_dsp/bitreader.c
  third_party/vpx/vpx_dsp/intrapred.c
  third_party/vpx/vpx_dsp/inv_txfm.c
  third_party/vpx/vpx_dsp/loopfilter.c
  third_party/vpx/vpx_dsp/prob.c
  third_party/vpx/vpx_dsp/skin_detection.c
  third_party/vpx/vpx_dsp/vpx_convolve.c
  third_party/vpx/vpx_dsp/vpx_dsp_rtcd.c
  third_party/vpx/vpx_mem/vpx_mem.c
  third_party/vpx/vpx_scale/generic/gen_scalers.c
  third_party/vpx/vpx_scale/generic/vpx_scale.c
  third_party/vpx/vpx_scale/generic/yv12config.c
  third_party/vpx/vpx_scale/generic/yv12extend.c
  third_party/vpx/vpx_scale/vpx_scale_rtcd.c
  third_party/vpx/vpx/src/vpx_codec.c
  third_party/vpx/vpx/src/vpx_decoder.c
  third_party/vpx/vpx/src/vpx_encoder.c
  third_party/vpx/vpx/src/vpx_image.c
  third_party/vpx/vpx_util/vpx_thread.c
  third_party/vpx/vpx_util/vpx_write_yuv_frame.c
  third_party/vpx/vpx_config.c)

add_library(vpx STATIC ${XPLAY_VPX_SOURCES})
target_include_directories(vpx PUBLIC third_party/vpx)
target_compile_features(vpx PRIVATE c_std_11)
if(MSVC)
  target_compile_definitions(vpx PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()


# ---------------------------------------------------------------------------
# xplay
# ---------------------------------------------------------------------------

find_package(Threads REQUIRED)

add_library(xplay_core STATIC
  src/decoder.cpp
  src/decode_miniaudio.cpp
  src/demux_ogg.cpp
  src/demux_matroska.cpp
  src/demux_mp4.cpp
  src/mp4_parse.cpp
  src/metadata.cpp
  src/playlist.cpp
  src/favorites.cpp
  src/probe.cpp
  src/state.cpp
  src/stats.cpp
  src/video_decode.cpp
  src/video_demux.cpp
  src/video_player.cpp)
target_include_directories(xplay_core PUBLIC src)
target_link_libraries(xplay_core PUBLIC
  xplay_miniaudio ogg vorbis opus vpx openh264 audiohero_aac dav1d)
if(UNIX AND NOT APPLE)
  target_link_libraries(xplay_core PUBLIC m)
endif()

if(WIN32)
  set(XPLAY_GUI_BACKEND src/gui/backend_win32.cpp)
elseif(APPLE)
  enable_language(OBJCXX)
  set(XPLAY_GUI_BACKEND src/gui/backend_cocoa.mm)
else()
  set(XPLAY_GUI_BACKEND src/gui/backend_x11.cpp)
endif()

add_executable(xplay
  src/main.cpp
  src/app.cpp
  src/audio_out.cpp
  src/player.cpp
  src/tui.cpp
  src/gui/gui.cpp
  src/gui/gui_app.cpp
  ${XPLAY_GUI_BACKEND})
target_include_directories(xplay PRIVATE src/gui third_party/stb)
if(UNIX AND NOT APPLE)
  target_include_directories(xplay PRIVATE third_party/x11/include)
endif()
target_link_libraries(xplay PRIVATE xplay_core Threads::Threads)
if(WIN32)
  target_link_libraries(xplay PRIVATE user32 gdi32)
elseif(APPLE)
  target_link_libraries(xplay PRIVATE "-framework Cocoa" "-framework CoreGraphics")
else()
  target_link_libraries(xplay PRIVATE ${CMAKE_DL_LIBS})
endif()
if(MINGW)
  target_link_options(xplay PRIVATE -static)
endif()
target_compile_options(xplay PRIVATE
  $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall -Wextra>)
target_compile_options(xplay_core PRIVATE
  $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall -Wextra>)

install(TARGETS xplay RUNTIME DESTINATION bin)
install(FILES man/xplay.1 DESTINATION share/man/man1)

enable_testing()
add_subdirectory(tests)

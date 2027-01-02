# Produces declarations for the handful of AVX2-dispatched kernels, with the
# lc_avx2_ prefix. Types come from the ordinary lioncore.h.
#
#   cmake -DHEADER=<lioncore.h> -DOUT=<lioncore_avx2.h> -P GenerateLioncoreAvx2Header.cmake

if(NOT HEADER OR NOT OUT)
  message(FATAL_ERROR "HEADER and OUT are required")
endif()

file(READ "${HEADER}" text)

set(names
  bgrx_to_i420
  bgrx_to_nv12
  i420_to_bgrx
  nv12_to_bgrx
  lcevc_encode_frame
  lcevc_decode_frame
  lcevc_encode_frame_residuals
  lcevc_decode_frame_prepare
  lcevc_encode_plane_residuals
  lcevc_decode_plane_residuals
  lcevc_enhance_2d_rows
  lcevc_upscale_u8_residual_s16_pa_rows
)

set(result "#ifndef LIONCORE_AVX2_H\n#define LIONCORE_AVX2_H\n#ifdef __cplusplus\nextern \"C\" {\n#endif\n")
foreach(name ${names})
  string(REGEX MATCH "extern [^\n]* lc_${name}\\([^\n]*\\);" prototype "${text}")
  if(NOT prototype)
    message(FATAL_ERROR "Declaration lc_${name} not found in ${HEADER}")
  endif()
  string(REPLACE " lc_" " lc_avx2_" renamed "${prototype}")
  string(APPEND result "${renamed}\n")
endforeach()
string(APPEND result "#ifdef __cplusplus\n}\n#endif\n#endif\n")
file(WRITE "${OUT}" "${result}")

# The icons are made from icons/lionremote.svg, which needs rsvg-convert and
# ImageMagick. They are in the repository, so this is only for changing them.

find_program(RSVG_EXECUTABLE rsvg-convert)
find_program(CONVERT_EXECUTABLE convert)

if(RSVG_EXECUTABLE AND CONVERT_EXECUTABLE)
  set(DIR ${CMAKE_CURRENT_SOURCE_DIR}/icons)
  set(PNGS "")
  foreach(SIZE 16 22 24 32 48 64 128 256)
    add_custom_command(OUTPUT ${DIR}/lionremote_${SIZE}.png
      COMMAND ${RSVG_EXECUTABLE} -w ${SIZE} ${DIR}/lionremote.svg
              -o ${DIR}/lionremote_${SIZE}.png
      DEPENDS ${DIR}/lionremote.svg)
    list(APPEND PNGS ${DIR}/lionremote_${SIZE}.png)
  endforeach()
  add_custom_command(OUTPUT ${DIR}/lionremote.ico
    COMMAND ${CONVERT_EXECUTABLE} ${PNGS} ${DIR}/lionremote.ico
    DEPENDS ${PNGS})
  add_custom_target(icons DEPENDS ${DIR}/lionremote.ico)
endif()

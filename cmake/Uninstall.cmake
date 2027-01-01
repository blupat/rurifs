# install の記録にあるファイルを消す。uninstall ターゲットが cmake -P で実行する。
#
# 入力: RURIFS_INSTALL_MANIFEST（install_manifest.txt のパス）

if(NOT EXISTS "${RURIFS_INSTALL_MANIFEST}")
  message(FATAL_ERROR "Install manifest not found: ${RURIFS_INSTALL_MANIFEST}")
endif()

file(STRINGS "${RURIFS_INSTALL_MANIFEST}" installed_files)

foreach(installed_file IN LISTS installed_files)
  set(path "$ENV{DESTDIR}${installed_file}")
  if(IS_SYMLINK "${path}" OR EXISTS "${path}")
    message(STATUS "Uninstalling: ${path}")
    file(REMOVE "${path}")
    if(IS_SYMLINK "${path}" OR EXISTS "${path}")
      message(FATAL_ERROR "Cannot remove: ${path}")
    endif()
  else()
    message(STATUS "Not found: ${path}")
  endif()
endforeach()

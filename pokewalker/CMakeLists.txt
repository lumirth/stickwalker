set(native "${CMAKE_CURRENT_BINARY_DIR}/pw")
set(artwork "${CMAKE_CURRENT_BINARY_DIR}/artwork")
set(SW_RESIDENT_ASSETS_HEADER "" CACHE FILEPATH
    "Resident artwork header extracted from an original Pokewalker ROM")

if(NOT CMAKE_SCRIPT_MODE_FILE)
  find_package(Python3 REQUIRED COMPONENTS Interpreter)
  set(port_tool "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/port.py")
  file(GLOB_RECURSE patches CONFIGURE_DEPENDS "${CMAKE_CURRENT_LIST_DIR}/patches/*")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    ${patches} "${CMAKE_CURRENT_LIST_DIR}/port.py" "${CMAKE_CURRENT_LIST_DIR}/upstream.sha256")
  execute_process(COMMAND ${port_tool} prepare "${native}" COMMAND_ERROR_IS_FATAL ANY)
  if(SW_RESIDENT_ASSETS_HEADER)
    configure_file("${SW_RESIDENT_ASSETS_HEADER}" "${artwork}/rom_assets.h" COPYONLY)
  else()
    configure_file("port/include/rom_assets.h" "${artwork}/rom_assets.h" COPYONLY)
  endif()
endif()

# Compile one definition of each game function. H8-only units are left out.
set(game
  application/pw_battle.c
  application/pw_builtin.c
  application/pw_carry_overflow.c
  application/pw_cutscenes.c
  application/pw_diary.c
  application/pw_dowsing.c
  application/pw_follower_events.c
  application/pw_follower_prompts.c
  application/pw_fourier.c
  application/pw_friend.c
  application/pw_home.c
  application/pw_local_settings.c
  application/pw_main.c
  application/pw_pack.c
  application/pw_pedometer.c
  application/pw_pictogram_menu.c
  application/pw_pokeradar.c
  application/pw_power.c
  application/pw_rtc.c
  application/pw_storage.c
  application/pw_trainer.c
  globals.c
  startup/h8_rominfo.c
  support/lib_clear.c
  support/lib_common.c)
list(TRANSFORM game PREPEND "${native}/src/")
idf_component_register(
  SRCS
    ${game}
    port/drivers/boot.c
    port/drivers/pw_battery.c
    port/drivers/pw_buzzer.c
    port/drivers/pw_eeprom_m95512_io.c
    port/drivers/pw_nt7508.c
    port/drivers/pw_player_input.c
    port/eeprom.c
    port/lifecycle.c
  INCLUDE_DIRS "include"
  PRIV_INCLUDE_DIRS "${artwork}" "port/include" "${native}/include" "port")

# Validate incremental builds too. Unchanged files keep their timestamps.
add_custom_target(check_pw COMMAND ${port_tool} check "${native}" VERBATIM)
add_dependencies(${COMPONENT_LIB} check_pw)
target_compile_features(${COMPONENT_LIB} PUBLIC c_std_11)
target_compile_options(${COMPONENT_LIB} PRIVATE -fno-strict-aliasing -fwrapv -fpack-struct=2
  -Wno-unknown-pragmas -Wno-pointer-to-int-cast -Wno-int-to-pointer-cast)

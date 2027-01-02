# Locate the Arduino libraries and the installed rp2040 core.
#
# Respects the same environment variables as arduino-cli:
#   ARDUINO_DIRECTORIES_USER (default: ~/Arduino)
#   ARDUINO_DIRECTORIES_DATA (default: ~/.arduino15)
# Both results can be overridden with -DARDUINO_LIBRARIES_DIR=, -DARDUINO_CORE_DIR=

if (NOT ARDUINO_LIBRARIES_DIR)
	if (DEFINED ENV{ARDUINO_DIRECTORIES_USER})
		set(ARDUINO_LIBRARIES_DIR "$ENV{ARDUINO_DIRECTORIES_USER}/libraries")
	else()
		set(ARDUINO_LIBRARIES_DIR "$ENV{HOME}/Arduino/libraries")
	endif()
endif()

# Sets ARDUINO_CORE_DIR to the newest installed version of the rp2040 core
macro(arduino_find_core)
	if (NOT ARDUINO_CORE_DIR)
		if (DEFINED ENV{ARDUINO_DIRECTORIES_DATA})
			set(_arduino_data_dir "$ENV{ARDUINO_DIRECTORIES_DATA}")
		else()
			set(_arduino_data_dir "$ENV{HOME}/.arduino15")
		endif()
		set(_arduino_cores_dir "${_arduino_data_dir}/packages/rp2040/hardware/rp2040")

		set(_arduino_core_version "0")
		file(GLOB _arduino_versions RELATIVE "${_arduino_cores_dir}" "${_arduino_cores_dir}/*")
		foreach (_version ${_arduino_versions})
			if (_version VERSION_GREATER _arduino_core_version AND
					EXISTS "${_arduino_cores_dir}/${_version}/cores/rp2040/api/String.h")
				set(_arduino_core_version "${_version}")
			endif()
		endforeach()

		if (_arduino_core_version STREQUAL "0")
			message(FATAL_ERROR "Arduino rp2040 core not found in ${_arduino_cores_dir}, set ARDUINO_CORE_DIR")
		endif()
		set(ARDUINO_CORE_DIR "${_arduino_cores_dir}/${_arduino_core_version}/cores/rp2040")
	endif()
	message(STATUS "Arduino core: ${ARDUINO_CORE_DIR}")
endmacro()

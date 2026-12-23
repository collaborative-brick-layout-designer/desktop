# bld_download(<out> <url> <SHA256=...>): fetches a FetchContent archive
# first, trying again when the site has a hiccup (GitHub answered 502 once
# and failed a whole CI job: FetchContent itself gives up on an HTTP error).
# <out> becomes the file, for FetchContent's URL; its URL_HASH still decides
# whether it is the right one. If every try fails <out> is the address
# itself, so FetchContent tries once more and says what is wrong (or uses
# the copy it unpacked before).
function(bld_download out url hash)
    string(REGEX REPLACE "^([A-Z0-9]+)=.*$" "\\1" algo "${hash}")
    string(REGEX REPLACE "^[A-Z0-9]+=" "" want "${hash}")
    string(SUBSTRING "${want}" 0 12 short)
    get_filename_component(name "${url}" NAME)
    # FetchContent unpacks by extension; a .crate is a .tar.gz.
    string(REGEX REPLACE "\\.crate$" ".tar.gz" name "${name}")
    set(file "${CMAKE_BINARY_DIR}/_downloads/${short}-${name}")
    if(EXISTS "${file}")
        file(${algo} "${file}" have)
        if(have STREQUAL want)
            set(${out} "${file}" PARENT_SCOPE)
            return()
        endif()
    endif()
    set(${out} "${url}" PARENT_SCOPE)
    if(FETCHCONTENT_FULLY_DISCONNECTED)
        return()
    endif()
    foreach(pause IN ITEMS 5 15 30 0)
        file(DOWNLOAD "${url}" "${file}" STATUS status INACTIVITY_TIMEOUT 60 TLS_VERIFY ON)
        list(GET status 0 code)
        if(code EQUAL 0)
            set(${out} "${file}" PARENT_SCOPE)
            return()
        endif()
        file(REMOVE "${file}")
        message(STATUS "Couldn't download ${url}: ${status}")
        if(pause GREATER 0)
            message(STATUS "Trying again in ${pause} s")
            execute_process(COMMAND "${CMAKE_COMMAND}" -E sleep ${pause})
        endif()
    endforeach()
endfunction()

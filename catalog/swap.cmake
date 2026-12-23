# Puts the program that was just linked in place of the one in use: cmake -DFROM=... -DTO=... -P swap.cmake
# A window that is open keeps the old file, under another name, until the next build after it was closed. The program is never missing.
cmake_path(GET TO PARENT_PATH folder)
cmake_path(GET TO STEM name)
file(GLOB old "${folder}/${name}-old-*.exe")
foreach(f ${old})
    file(REMOVE "${f}")   # one that still runs stays
endforeach()
file(COPY_FILE "${FROM}" "${folder}/${name}-new.exe")
if(EXISTS "${TO}")
    string(TIMESTAMP now "%Y%m%d%H%M%S")
    file(RENAME "${TO}" "${folder}/${name}-old-${now}.exe")
endif()
file(RENAME "${folder}/${name}-new.exe" "${TO}")
file(REMOVE "${folder}/${name}-old-${now}.exe")

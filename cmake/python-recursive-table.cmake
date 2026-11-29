# flatc 25.12 emits an eager self-import and a qualified reference to its
# own native class for a recursive table. Both classes live in this module.
get_filename_component(table "${module}" NAME_WE)
get_filename_component(directory "${module}" DIRECTORY)
get_filename_component(group "${directory}" NAME)
set(qualified "Tsugumi.${group}.${table}")
file(READ "${module}" generated)
string(REPLACE "from ${qualified} import ${table}\n" "" generated "${generated}")
string(REPLACE "${qualified}.${table}T" "${table}T" generated "${generated}")
file(WRITE "${module}" "${generated}")

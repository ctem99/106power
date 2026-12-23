# SPDX-License-Identifier: MIT
#
# Mesa's OpenGL with its r300 driver and its software driver, in one program: r300_model.c.

executable(
  'r300_model',
  files('r300_model.c', 'r300_winsys.c', 'card.c'),
  include_directories : [
    inc_include, inc_src, inc_mesa, inc_gallium, inc_gallium_aux, inc_gallium_winsys, inc_gallium_drivers,
  ],
  link_whole : [libglapi],
  link_with : [libmesa, libgallium, libws_null],
  dependencies : [driver_r300, driver_swrast, dep_thread, idep_mesautil, idep_nir, idep_xmlconfig],
  install : false,
)

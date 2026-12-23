# SPDX-License-Identifier: MIT
#
# r300_model, the program of src/p36-r300, over RadeonAccel.kext: Mesa's OpenGL with its r300 driver and its software driver.

executable(
  'r300_model',
  files('r300_model.c', 'accel_winsys.c'),
  c_args : ['-DR300_ACCEL'],
  link_args : ['-framework', 'IOKit', '-framework', 'CoreFoundation'],
  include_directories : [
    inc_include, inc_src, inc_mesa, inc_gallium, inc_gallium_aux, inc_gallium_winsys, inc_gallium_drivers,
  ],
  link_whole : [libglapi],
  link_with : [libmesa, libgallium, libws_null],
  dependencies : [driver_r300, driver_swrast, dep_thread, idep_mesautil, idep_nir, idep_xmlconfig],
  install : false,
)

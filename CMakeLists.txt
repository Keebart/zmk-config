if(CONFIG_LOW_BATTERY_BLINK)
  target_sources(app PRIVATE src/low_battery_blink.c)
endif()

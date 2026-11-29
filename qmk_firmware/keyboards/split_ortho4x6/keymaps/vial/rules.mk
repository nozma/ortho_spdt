VIA_ENABLE = yes
VIAL_ENABLE = yes
VIAL_INSECURE = yes

POINTING_DEVICE_ENABLE = yes
SPLIT_POINTING_ENABLE = yes
POINTING_DEVICE_COMBINED = yes
POINTING_DEVICE_DRIVER = custom
SRC += paw3222.c
SRC += tb.c

# Override dynamic_keymap_reset
LDFLAGS += -Wl,-wrap=dynamic_keymap_reset

ifeq ($(WHEEL_PROBE),serial)
    VIRTSER_ENABLE = yes
    OPT_DEFS += -DLEFT_PIXEL_SCROLL
    SRC += left_pixel_scroll.c
endif

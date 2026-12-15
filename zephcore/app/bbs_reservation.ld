/* ZTC: keep the complete image and one signing sector below BBS data. */
#include <zephyr/devicetree.h>
ASSERT(_image_drom_start + _image_drom_size + 0x1000 <=
       DT_REG_ADDR(DT_NODELABEL(bbs_data)) - DT_REG_ADDR(DT_NODELABEL(slot0_partition)),
       "Firmware overlaps the BBS reservation")

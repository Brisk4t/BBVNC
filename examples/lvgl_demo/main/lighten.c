#include "sdkconfig.h"

#include "lighten.h"

#if CONFIG_DEMO_LIGHT_UI
#include "lvgl_private.h" // to reach the styles attached to an object

// Shadows are wide soft gradients that compress badly and redraw a large area
// around every widget that changes; transitions take several frames per
// press. Styles are shared (theme styles by every widget of a kind), so
// editing the ones in use covers most widgets created later too.
static void strip_style(lv_style_t *style)
{
    lv_style_value_t v;
    if (lv_style_is_const(style)) {
        return;
    }
    if (lv_style_get_prop(style, LV_STYLE_SHADOW_WIDTH, &v) == LV_STYLE_RES_FOUND ||
        lv_style_get_prop(style, LV_STYLE_SHADOW_OPA, &v) == LV_STYLE_RES_FOUND ||
        lv_style_get_prop(style, LV_STYLE_SHADOW_SPREAD, &v) == LV_STYLE_RES_FOUND) {
        lv_style_set_shadow_opa(style, LV_OPA_TRANSP);
    }
    lv_style_remove_prop(style, LV_STYLE_TRANSITION);
}

// One object: its styles, and no coasting or bouncing when scrolled
static void lighten(lv_obj_t *obj)
{
    for (uint32_t i = 0; i < obj->style_cnt; i++) {
        if (!obj->styles[i].is_trans) {
            strip_style((lv_style_t *)obj->styles[i].style);
        }
    }
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLL_MOMENTUM | LV_OBJ_FLAG_SCROLL_ELASTIC);
    for (uint32_t i = 0; i < lv_obj_get_child_count(obj); i++) {
        lighten(lv_obj_get_child(obj, i));
    }
}
#endif

void lighten_tree(lv_obj_t *root)
{
#if CONFIG_DEMO_LIGHT_UI
    lighten(root);
    lv_obj_report_style_change(NULL); // shared styles changed: refresh every widget
#endif
}

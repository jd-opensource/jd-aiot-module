/**
 * raw_img_decoder.h
 *
 * 自定义 LVGL 图片解码器:处理无头的纯 RAW RGB565 图(SquareLine "Binary raw" 导出的 .bin)。
 *  - info_cb 把图片头(magic/RGB565/466x466/stride 932)写死在代码里,不从文件读头;
 *  - open_cb 从文件偏移 0 读整帧像素到 draw_buf,并交给 LVGL image cache(按需加载 + LRU 淘汰);
 *  - 只认 ".bin" 文件源;因在 lv_init() 后注册(位于解码器链表头),先于内置 bin 解码器接管。
 * 用途:SquareLine 的 .bin 可直接丢进来用,省掉给每个图补 12 字节头的步骤。
 */
#ifndef RAW_IMG_DECODER_H
#define RAW_IMG_DECODER_H

#ifdef __cplusplus
extern "C" {
#endif

/* 在 lv_init() 之后调用一次:注册 .raw RGB565 解码器。 */
void raw_img_decoder_init(void);

#ifdef __cplusplus
}
#endif

#endif /* RAW_IMG_DECODER_H */

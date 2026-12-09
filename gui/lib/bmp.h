#ifndef BMP_H
#define BMP_H
#include <stdint.h>

// Códigos de retorno de bmp_view
#define BMP_OK               0
#define BMP_ERR_NOFILE      -1   // arquivo não encontrado no VFS
#define BMP_ERR_NOT_BMP     -2   // não começa com "BM"
#define BMP_ERR_UNSUPPORTED -3   // compressão ou profundidade de cor não suportada
#define BMP_ERR_BAD_SIZE    -4   // largura/altura inválidas

// Mostra um BMP em tela cheia (modo 13h) e retorna quando o usuário aperta uma
// tecla; depois volta sozinho pro modo de onde veio (Balloon ou shell de texto). Suporta 1, 4, 8, 24 e 32 bpp sem compressão.
int bmp_view(const char *path);   // caminho do VFS (ex.: "A:/fotos/x.bmp")

#endif
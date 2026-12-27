#pragma once

// Nominal frequencies. PLL1P and PLL1R keep running when HCLK is divided.
#define BEAN_SYSCLK_HZ 36864000u
#define BEAN_SPI_MBR 2u
#define BEAN_SPI_MBR_SAFE 3u
#define BEAN_SPI_HZ (BEAN_SYSCLK_HZ >> (1u+BEAN_SPI_MBR))
#define BEAN_SPI_SAFE_HZ (BEAN_SYSCLK_HZ >> (1u+BEAN_SPI_MBR_SAFE))
#define BEAN_ADF_HZ    24576000u
#define BEAN_CCK_DIV   8u
#define BEAN_PDM_HZ    (BEAN_ADF_HZ / BEAN_CCK_DIV)
#define BEAN_CIC_DIV   16u
#define BEAN_PCM_HZ    (BEAN_PDM_HZ / BEAN_CIC_DIV / 4u)
#define BEAN_PLL_M     3u
#define BEAN_PLL_N     27u
#define BEAN_PLL_FRAC  5308u
#define BEAN_PLL_P     6u
#define BEAN_PLL_R     4u

#define BEAN_VCO_HZ ((16000000ull * (8192u * BEAN_PLL_N + BEAN_PLL_FRAC)) / (8192u * BEAN_PLL_M))
_Static_assert(BEAN_VCO_HZ >= 128000000 && BEAN_VCO_HZ <= 330000000, "VOS3 VCO limit");
_Static_assert(BEAN_SYSCLK_HZ <= 50000000 && BEAN_PLL_R % 2 == 0, "VOS3 SYSCLK limit");
_Static_assert(BEAN_VCO_HZ / BEAN_PLL_R > BEAN_SYSCLK_HZ - 100 &&
               BEAN_VCO_HZ / BEAN_PLL_R < BEAN_SYSCLK_HZ + 100, "PLL1R frequency");
_Static_assert(BEAN_VCO_HZ / BEAN_PLL_P > BEAN_ADF_HZ - 100 &&
               BEAN_VCO_HZ / BEAN_PLL_P < BEAN_ADF_HZ + 100, "PLL1P frequency");
_Static_assert(BEAN_PDM_HZ == 3072000 && BEAN_PCM_HZ == 48000, "IM69D128S clocks");

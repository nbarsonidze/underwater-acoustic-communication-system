#pragma once
#include <cstdint>
#include <cassert>
using esp_err_t = int;
using adc_continuous_handle_t = void *;
constexpr int ESP_OK = 0, ESP_ERR_TIMEOUT = 1;
namespace AdcMock {
  inline unsigned starts=0,stops=0,deinits=0,flushes=0;
  inline int readResult=ESP_ERR_TIMEOUT;
}
constexpr int ADC_ATTEN_DB_12 = 3, ADC_UNIT_1 = 0, ADC_CONV_SINGLE_UNIT_1 = 1;
constexpr int ADC_DIGI_OUTPUT_FORMAT_TYPE1 = 0;
struct adc_continuous_handle_cfg_t { uint32_t max_store_buf_size, conv_frame_size; };
struct adc_digi_pattern_config_t { uint8_t atten, channel, unit, bit_width; };
struct adc_continuous_config_t {
  uint32_t sample_freq_hz;
  int conv_mode, format, pattern_num;
  adc_digi_pattern_config_t *adc_pattern;
};
#define ESP_ERROR_CHECK(expr) do { const int result = expr; assert(result == 0); } while (0)
inline int adc_continuous_new_handle(adc_continuous_handle_cfg_t *, adc_continuous_handle_t *) { return 0; }
inline int adc_continuous_config(adc_continuous_handle_t, adc_continuous_config_t *) { return 0; }
inline int adc_continuous_start(adc_continuous_handle_t) { ++AdcMock::starts; return 0; }
inline int adc_continuous_stop(adc_continuous_handle_t) { ++AdcMock::stops; return 0; }
inline int adc_continuous_deinit(adc_continuous_handle_t) { ++AdcMock::deinits; return 0; }
inline int adc_continuous_flush_pool(adc_continuous_handle_t) { ++AdcMock::flushes; return 0; }
inline int adc_continuous_read(adc_continuous_handle_t, uint8_t *, uint32_t, uint32_t *bytes, uint32_t) {
  *bytes=0; return AdcMock::readResult;
}

struct adc_continuous_evt_data_t {};
struct adc_continuous_evt_cbs_t { bool (*on_pool_ovf)(adc_continuous_handle_t,const adc_continuous_evt_data_t*,void*); };
inline int adc_continuous_register_event_callbacks(adc_continuous_handle_t,adc_continuous_evt_cbs_t*,void*) { return 0; }

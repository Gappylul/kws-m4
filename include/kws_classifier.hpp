#pragma once

#include "arm_nn_types.h"
#include "arm_nnfunctions.h"
#include "kws_weights.hpp"
#include <array>
#include <cstdint>

class KwsClassifier {
public:
    bool predict(const std::array<int8_t, kws_model::kInputSize>& input,
                 std::array<int8_t, kws_model::kNumClasses>& logits_out) noexcept {
        cmsis_nn_context ctx{};
        ctx.buf = nullptr;
        ctx.size = 0;

        cmsis_nn_fc_params fc1_params{};
        fc1_params.input_offset   = 0;
        fc1_params.filter_offset  = 0;
        fc1_params.output_offset  = 0;
        fc1_params.activation.min = 0;
        fc1_params.activation.max = 127;

        cmsis_nn_per_tensor_quant_params fc1_quant{};
        fc1_quant.multiplier = kws_model::kFc1Multiplier;
        fc1_quant.shift      = kws_model::kFc1Shift;

        cmsis_nn_dims fc1_in_dims{1, 1, 1, kws_model::kInputSize};
        cmsis_nn_dims fc1_wt_dims{kws_model::kInputSize, 1, 1, kws_model::kHiddenSize};
        cmsis_nn_dims fc1_bs_dims{1, 1, 1, kws_model::kHiddenSize};
        cmsis_nn_dims fc1_out_dims{1, 1, 1, kws_model::kHiddenSize};

        if (arm_fully_connected_s8(&ctx,
                                   &fc1_params,
                                   &fc1_quant,
                                   &fc1_in_dims,
                                   input.data(),
                                   &fc1_wt_dims,
                                   kws_model::kFc1Weights.data(),
                                   &fc1_bs_dims,
                                   kws_model::kFc1Bias.data(),
                                   &fc1_out_dims,
                                   hidden_.data()) != ARM_CMSIS_NN_SUCCESS) {
            return false;
        }

        cmsis_nn_fc_params fc2_params{};
        fc2_params.input_offset   = 0;
        fc2_params.filter_offset  = 0;
        fc2_params.output_offset  = 0;
        fc2_params.activation.min = -128;
        fc2_params.activation.max = 127;

        cmsis_nn_per_tensor_quant_params fc2_quant{};
        fc2_quant.multiplier = kws_model::kFc2Multiplier;
        fc2_quant.shift      = kws_model::kFc2Shift;

        cmsis_nn_dims fc2_in_dims{1, 1, 1, kws_model::kHiddenSize};
        cmsis_nn_dims fc2_wt_dims{kws_model::kHiddenSize, 1, 1, kws_model::kNumClasses};
        cmsis_nn_dims fc2_bs_dims{1, 1, 1, kws_model::kNumClasses};
        cmsis_nn_dims fc2_out_dims{1, 1, 1, kws_model::kNumClasses};

        return arm_fully_connected_s8(&ctx,
                                      &fc2_params,
                                      &fc2_quant,
                                      &fc2_in_dims,
                                      hidden_.data(),
                                      &fc2_wt_dims,
                                      kws_model::kFc2Weights.data(),
                                      &fc2_bs_dims,
                                      kws_model::kFc2Bias.data(),
                                      &fc2_out_dims,
                                      logits_out.data()) == ARM_CMSIS_NN_SUCCESS;
    }

private:
    alignas(4) std::array<int8_t, kws_model::kHiddenSize> hidden_{};
};
#include "skyisle/island/local_watershed.hpp"

#include <cmath>
#include <stdexcept>

namespace skyisle::island {

void LocalWaterForcing::validate_antecedent() const {
    if (antecedent_rain_mm.size() != antecedent_temp_c.size())
        throw std::invalid_argument("watershed antecedent rain and temperature counts differ");
    for (size_t i = 0; i < antecedent_rain_mm.size(); ++i)
        if (!(antecedent_rain_mm[i] >= 0.) || !std::isfinite(antecedent_rain_mm[i]) || !std::isfinite(antecedent_temp_c[i]))
            throw std::invalid_argument("watershed antecedent weather must have finite temperature and nonnegative finite rainfall");
}

} // namespace skyisle::island

// Shared data and numeric helpers; includer supplies the namespace and std headers.
/** Stable coordinate modes of the separate, versioned range geometry record. */
enum class RuntimeRangeGeometryModeV1 : std::int32_t
{
    PixelGrid = 0,
    UniformPhysical = 1,
    ExplicitXY = 2,
    AffinePhysical = 3
};

/** Native unit of the geometry; Unspecified is not a millimeter claim. */
enum class RuntimeRangeGeometryUnitV1 : std::int32_t
{
    Millimeter = 0,
    Micrometer = 1,
    Nanometer = 2,
    Unspecified = 3
};

/**
 * @brief Data-only companion to the unchanged RuntimeRangeView for one range resource.
 *
 * For AffinePhysical, P(column,row) = (xOffset,yOffset)
 * + column*(xScale,yColumnStep) + row*(xRowStep,yScale).
 * UniformPhysical uses the same equation with zero cross terms.
 * PixelGrid and ExplicitXY have no calibrated grid basis in this record.
 * All six values are in the declared native unit; Z calibration and sample
 * storage remain in the range view. Unspecified preserves bare numbers.
 */
struct RuntimeRangeGeometryViewV1
{
    RuntimeRangeGeometryModeV1 xyCoordinateMode = RuntimeRangeGeometryModeV1::PixelGrid;
    RuntimeRangeGeometryUnitV1 lengthUnit = RuntimeRangeGeometryUnitV1::Unspecified;
    double xScale = 1.0;
    double yScale = 1.0;
    double xOffset = 0.0;
    double yOffset = 0.0;
    double xRowStep = 0.0;
    double yColumnStep = 0.0;
};

static_assert(std::is_standard_layout_v<RuntimeRangeGeometryViewV1>);
static_assert(std::is_trivially_copyable_v<RuntimeRangeGeometryViewV1>);
static_assert(offsetof(RuntimeRangeGeometryViewV1, xyCoordinateMode) == 0U);
static_assert(offsetof(RuntimeRangeGeometryViewV1, lengthUnit) == 4U);
static_assert(offsetof(RuntimeRangeGeometryViewV1, xScale) == 8U);
static_assert(offsetof(RuntimeRangeGeometryViewV1, yColumnStep) == 48U);
static_assert(sizeof(RuntimeRangeGeometryViewV1) == 56U);

/**
 * @brief Shared usability rule for a geometry companion against its selected Range.
 * @details The selected tuple (mode, unit, X/Y scales and offsets) must match
 * the geometry exactly, every coefficient must be finite, X/Y planes must be
 * paired and present only for ExplicitXY, non-affine modes must have zero cross
 * terms, UniformPhysical needs finite non-zero diagonal scales, PixelGrid
 * needs its unit basis, and an affine basis must be non-singular. Neither the
 * wrapper nor the Runtime keeps a second copy of these rules.
 */
[[nodiscard]] inline bool runtimeRangeGeometryMatchesSelectedRange(
    const RuntimeRangeGeometryViewV1& geometry,
    const std::int32_t xyCoordinateMode, const std::int32_t lengthUnit,
    const double xScale, const double yScale,
    const double xOffset, const double yOffset,
    const bool hasXValues, const bool hasYValues) noexcept
{
    using Mode = RuntimeRangeGeometryModeV1;
    using Unit = RuntimeRangeGeometryUnitV1;
    if (xyCoordinateMode != static_cast<std::int32_t>(geometry.xyCoordinateMode)
        || lengthUnit != static_cast<std::int32_t>(geometry.lengthUnit)
        || xScale != geometry.xScale || yScale != geometry.yScale
        || xOffset != geometry.xOffset || yOffset != geometry.yOffset) return false;
    if (geometry.lengthUnit != Unit::Millimeter && geometry.lengthUnit != Unit::Micrometer
        && geometry.lengthUnit != Unit::Nanometer && geometry.lengthUnit != Unit::Unspecified) return false;
    for (const double coefficient : {geometry.xScale, geometry.yScale, geometry.xOffset,
                                     geometry.yOffset, geometry.xRowStep, geometry.yColumnStep}) {
        if (!std::isfinite(coefficient)) return false;
    }
    if (hasXValues != hasYValues) return false;
    if (geometry.xyCoordinateMode == Mode::AffinePhysical) {
        const double determinant = geometry.xScale * geometry.yScale - geometry.xRowStep * geometry.yColumnStep;
        return !hasXValues && std::isfinite(determinant) && determinant != 0.0;
    }
    if (geometry.xRowStep != 0.0 || geometry.yColumnStep != 0.0) return false;
    switch (geometry.xyCoordinateMode) {
    case Mode::PixelGrid:
        return !hasXValues && geometry.xScale == 1.0 && geometry.yScale == 1.0
            && geometry.xOffset == 0.0 && geometry.yOffset == 0.0;
    case Mode::UniformPhysical:
        return !hasXValues && std::abs(geometry.xScale) >= (std::numeric_limits<double>::min)()
            && std::abs(geometry.yScale) >= (std::numeric_limits<double>::min)();
    case Mode::ExplicitXY:
        return hasXValues;
    case Mode::AffinePhysical:
        break;
    }
    return false;
}

/** Column and row step vectors of a calibrated basis, in the declared native unit. */
struct RuntimeRangeGridBasisV1
{
    std::array<double, 2> column;
    std::array<double, 2> row;
};

[[nodiscard]] constexpr std::optional<RuntimeRangeGridBasisV1> nativeRangeGridBasis(
    const RuntimeRangeGeometryViewV1& geometry) noexcept
{
    using Mode = RuntimeRangeGeometryModeV1;
    if (geometry.xyCoordinateMode != Mode::UniformPhysical
        && geometry.xyCoordinateMode != Mode::AffinePhysical) {
        return std::nullopt;
    }
    const bool affine = geometry.xyCoordinateMode == Mode::AffinePhysical;
    return RuntimeRangeGridBasisV1{
        {geometry.xScale, affine ? geometry.yColumnStep : 0.0},
        {affine ? geometry.xRowStep : 0.0, geometry.yScale}
    };
}

/**
 * Relative displacement in native units, evaluated directly from the basis.
 * Avoid subtracting two absolute coordinates after adding a large origin.
 */
[[nodiscard]] constexpr std::optional<std::array<double, 2>> nativeRangeGridDisplacement(
    const RuntimeRangeGeometryViewV1& geometry, const std::int32_t columnDelta,
    const std::int32_t rowDelta) noexcept
{
    const auto basis = nativeRangeGridBasis(geometry);
    if (!basis) return std::nullopt;
    return std::array<double, 2>{
        static_cast<double>(columnDelta) * basis->column[0] + static_cast<double>(rowDelta) * basis->row[0],
        static_cast<double>(columnDelta) * basis->column[1] + static_cast<double>(rowDelta) * basis->row[1]
    };
}

/** Positive column/row pitch magnitudes in native units, not the signed diagonal entries. */
[[nodiscard]] inline std::optional<std::array<double, 2>> nativeRangeGridPitch(
    const RuntimeRangeGeometryViewV1& geometry) noexcept
{
    const auto basis = nativeRangeGridBasis(geometry);
    if (!basis) return std::nullopt;
    return std::array<double, 2>{std::hypot(basis->column[0], basis->column[1]),
                                 std::hypot(basis->row[0], basis->row[1])};
}

/** Evaluate a calibrated grid coordinate in native units, without conversion or sample copies. */
[[nodiscard]] constexpr std::optional<std::array<double, 2>> nativeRangeGridXY(
    const RuntimeRangeGeometryViewV1& geometry, const std::int32_t column,
    const std::int32_t row) noexcept
{
    const auto basis = nativeRangeGridBasis(geometry);
    if (!basis) return std::nullopt;
    return std::array<double, 2>{
        geometry.xOffset + static_cast<double>(column) * basis->column[0]
            + static_cast<double>(row) * basis->row[0],
        geometry.yOffset + static_cast<double>(column) * basis->column[1]
            + static_cast<double>(row) * basis->row[1]
    };
}

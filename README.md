# luaSGF
Lua bindings for the [Savitzky-Golay-Filter Implementation](https://github.com/OneLuaPro/Savitzky-Golay-Filter) for data filtering or smoothing.

## Function Reference

This section describes the modern object-oriented API. Using this approach is highly recommended as it allows you to reuse precomputed filter weights for multiple data sets, significantly improving performance.

### `new()`

Creates a new filter object. This is the recommended way to use the library as it precomputes filter weights for better performance.

```lua
local sgf = require("luaSGF")

local config = {
    half_window = 5,                 -- n: window of 2n+1 points, 1 to 32
    poly_order = 2,                  -- m: 0 to 10, less than 2n+1
    derivative = 0,                  -- 0 to 4, at most m (default 0)
    time_step = 1.0,                 -- scales derivatives (default 1.0)
    boundary = sgf.BOUNDARY_REFLECT  -- default BOUNDARY_POLYNOMIAL
}

local filter = sgf.new(config)
```

A missing setting or one outside these ranges raises an error that names it.

**Precision**: The calculation uses single precision, about 7 significant digits. If small changes on top of a large offset matter, subtract the offset before filtering.

**Boundary Modes**:

- `sgf.BOUNDARY_POLYNOMIAL`: Asymmetric polynomial fit (default)
- `sgf.BOUNDARY_REFLECT`: Mirror data at boundaries
- `sgf.BOUNDARY_PERIODIC`: Wrap data around (for periodic signals)
- `sgf.BOUNDARY_CONSTANT`: Extend edge values

## Filter Methods

Once a filter object is created via `new()`, the following methods are available. The following description assumes the filter has been created with `local filter = sgf.new(config)` upfront.

### `filter:apply(data)`

Applies the filter to the input table. Returns a **new** table of the same length. Boundary regions are handled according to the filter's configuration. A table that is shorter than the window (2n+1 values), has holes or contains values that are not numbers raises an error.

```lua
-- half_window = 5 needs at least 11 values
local data = {1.1, 2.1, 1.9, 4.2, 3.8, 5.1, 6.3, 5.9, 8.2, 7.7, 9.0, 10.4}
local smoothed = filter:apply(data)
print(#smoothed)  -- 12
```

**Real-time data**: With `BOUNDARY_POLYNOMIAL` the last value of the result depends only on present and past data. Apply such a filter to the last 2n+1 samples and take the last value:

```lua
local realtime = sgf.new({half_window = 5, poly_order = 2})
local samples = {1.1, 2.1, 1.9, 4.2, 3.8, 5.1, 6.3, 5.9, 8.2, 7.7, 9.0}
local latest = realtime:apply(samples)[#samples]
```

### `filter:apply_valid(data)`

Applies the filter but returns only the "valid" part where the window fully fits the data. No boundary extrapolation is performed.

**Result length** = `input_length - 2 * half_window`.

```lua
local valid_data = filter:apply_valid(data)
print(#valid_data)  -- 2
```

### `filter:destroy()`

Manually destroys the filter and frees C memory. Note: This is also handled automatically by the Lua Garbage Collector.

## Legacy Function Reference

### `calc()` / `__call()`

For backward compatibility, the module can be called directly or via `.calc()`. This creates a temporary filter for a single use. Launches the data filtering process on an input data table ***rawData*** using the following parameters:

- ***halfWindowSize***: Defines the filter window width. Actual filter window has a size of 2 * halfWindowSize + 1. Valid range is 1 to 32.
- ***polynomialOrder***: The order of the polynomial used to fit the samples. Valid range is 0 to 10, and it must be less than 2 * halfWindowSize + 1.
- ***derivativeOrder***: The order of the derivative to compute. Valid range is 0 to 4, and it must not be greater than polynomialOrder. The value 0 means to filter the data without differentiating.
- ***targetPoint***: Must be 0, other values return an error. The filter smooths data based on both future and past values. For real-time data see `filter:apply(data)`.
- ***rawData***: Table (with "natural" Lua 1-based indexing) containing the numbers to be smoothed. Holes and values that are not numbers return an error.

```Lua
local sgf = require("luaSGF")

-- Signature 1
local result, errmsg = sgf.calc(halfWindowSize, polynomialOrder,
                                targetPoint, derivativeOrder, rawData)
-- Signature 2
local result, errmsg = sgf(halfWindowSize, polynomialOrder,
                           targetPoint, derivativeOrder, rawData)

-- On success: result is a table with the smoothed data, errmsg is nil
-- On failure: result is nil, errmsg describes the error
```

### `_VERSION`

A string with the version of the module. Example:

```Lua
> sgf = require("luaSGF")
> sgf._VERSION
luaSGF 2.1.0
```

## Further Reading

- <https://en.wikipedia.org/wiki/Savitzky%E2%80%93Golay_filter>
- <https://github.com/Tugbars/Savitzky-Golay-Filter>
- <https://www.mathworks.com/help/signal/ref/sgolayfilt.html>
- <https://docs.scipy.org/doc/scipy/reference/generated/scipy.signal.savgol_filter.html>

## License

See <https://github.com/OneLuaPro/luaSGF/blob/master/LICENSE>.

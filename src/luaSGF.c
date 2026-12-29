/*
MIT License

Copyright (c) 2025-2026 The OneLuaPro project authors

Permission is hereby granted, free of charge, to any person obtaining a copy of
this software and associated documentation files (the "Software"), to deal in 
the Software without restriction, including without limitation the rights to 
use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of
the Software, and to permit persons to whom the Software is furnished to do so,
subject to the following conditions:

The above copyright notice and this permission notice shall be included in all 
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
*/

#include <lua.h>
#include <lauxlib.h>
#include <lualib.h>

#include <float.h>
#include <math.h>
#include <stdint.h>
#include <string.h>
#include <savgolFilter.h>

#define LUASGF_VERSION "luaSGF 2.1.0"
#define LUASGF_METATABLE "luaSGF.Filter"

#define STRINGIFY(x) #x
#define TOSTRING(x) STRINGIFY(x)

/**
 * Savitzky-Golay Filter Module for Lua.
 * @module luaSGF
 */

/*============================================================================
 * HELPERS
 *============================================================================*/
/*
 * False for nan and infinity. Looks at the bits of the number, because icx
 * assumes by default that these values do not occur and removes isfinite().
 */
static int util_is_finite(double value) {
  uint64_t bits;
  memcpy(&bits, &value, sizeof(bits));
  return ((bits >> 52) & 0x7FF) != 0x7FF;
}

/*
 * Checks the filter settings and stores them in cfg. The C library keeps the
 * integers in 8 bits and does not check all of them, so this has to happen
 * before the conversion. Returns NULL or a message.
 */
static const char *util_set_config(SavgolConfig *cfg, lua_Integer half_window,
				   lua_Integer poly_order,
				   lua_Integer derivative,
				   lua_Number time_step, lua_Integer boundary) {
  if (half_window < 1 || half_window > SAVGOL_MAX_HALF_WINDOW) {
    return "half_window must be from 1 to " TOSTRING(SAVGOL_MAX_HALF_WINDOW);
  }
  if (poly_order < 0 || poly_order > SAVGOL_MAX_POLY_ORDER) {
    return "poly_order must be from 0 to " TOSTRING(SAVGOL_MAX_POLY_ORDER);
  }
  if (poly_order > 2 * half_window) {
    return "poly_order must be less than the window size (2 * half_window + 1)";
  }
  if (derivative < 0 || derivative > SAVGOL_MAX_DERIVATIVE) {
    return "derivative must be from 0 to " TOSTRING(SAVGOL_MAX_DERIVATIVE);
  }
  if (derivative > poly_order) {
    return "derivative must not be greater than poly_order";
  }
  if (boundary != SAVGOL_BOUNDARY_POLYNOMIAL &&
      boundary != SAVGOL_BOUNDARY_REFLECT &&
      boundary != SAVGOL_BOUNDARY_PERIODIC &&
      boundary != SAVGOL_BOUNDARY_CONSTANT) {
    return "boundary must be one of the BOUNDARY_ constants";
  }
  if (!util_is_finite(time_step) || time_step <= 0) {
    return "time_step must be a finite number greater than 0";
  }
  /* The library divides by time_step^derivative in single precision */
  double scale = pow(time_step, (double)derivative);
  if (time_step < FLT_MIN || time_step > FLT_MAX ||
      scale < FLT_MIN || scale > 1.0 / FLT_MIN) {
    return "time_step is too small or too large for single precision";
  }

  cfg->half_window = (uint8_t)half_window;
  cfg->poly_order = (uint8_t)poly_order;
  cfg->derivative = (uint8_t)derivative;
  cfg->time_step = (float)time_step;
  cfg->boundary = (SavgolBoundaryMode)boundary;
  return NULL;
}

/* Reads an integer field of the configuration table at index 1 */
static lua_Integer util_int_field(lua_State *L, const char *name,
				  int required, lua_Integer def) {
  int isint;
  if (lua_getfield(L, 1, name) == LUA_TNIL && !required) {
    lua_pop(L, 1);
    return def;
  }
  lua_Integer value = lua_tointegerx(L, -1, &isint);
  if (!isint) {
    luaL_argerror(L, 1, lua_pushfstring(L, "%s must be an integer", name));
  }
  lua_pop(L, 1);
  return value;
}

/*
 * Copies the table at index idx to a new array of floats, which is left on the
 * stack as userdata: Lua frees it, also after an error. Returns NULL and leaves
 * a message on the stack if a value is not a number.
 */
static float *util_read_data(lua_State *L, int idx, size_t len) {
  float *data = (float *)lua_newuserdata(L, len * sizeof(float));
  for (size_t i = 1; i <= len; i++) {
    int isnum;
    int type = lua_rawgeti(L, idx, (lua_Integer)i);
    data[i - 1] = (float)lua_tonumberx(L, -1, &isnum);
    if (!isnum) {
      if (type == LUA_TNIL) {
	lua_pushfstring(L, "input table has a hole at index %I", (LUAI_UACINT)i);
      }
      else {
	lua_pushfstring(L, "number expected at index %I of the input table, "
			"got %s", (LUAI_UACINT)i, lua_typename(L, type));
      }
      return NULL;
    }
    lua_pop(L, 1);
  }
  return data;
}

/* Pushes a new table with the len values of data */
static void util_push_data(lua_State *L, const float *data, size_t len) {
  lua_createtable(L, (int)len, 0);
  for (size_t i = 0; i < len; i++) {
    lua_pushnumber(L, (lua_Number)data[i]);
    lua_rawseti(L, -2, (lua_Integer)(i + 1));
  }
}

/*============================================================================
 * LIFECYCLE
 *============================================================================*/
/**
 * Boundary handling modes.
 * Use these constants for the `config.boundary` field.
 * @section Boundary_Modes
 */

/** Asymmetric polynomial fit (default). 
 * @field BOUNDARY_POLYNOMIAL */
/** Mirror data at boundaries. 
 * @field BOUNDARY_REFLECT */
/** Wrap data around (for periodic signals). 
 * @field BOUNDARY_PERIODIC */
/** Extend edge values. 
 * @field BOUNDARY_CONSTANT */

/**
 * Functions and filter methods.
 * @section Functions
 */

/**
 * Creates a new SavgolFilter instance.
 * This constructor initializes the filter with the provided configuration and
 * precomputes the coefficients. The calculation uses single precision, about 7
 * significant digits.
 * @function new
 * @tparam table config Configuration table for the filter.
 * @tparam int config.half_window Half-window size (n), 1 to 32. The total window size is 2n+1.
 * @tparam int config.poly_order Polynomial order (m) for the fit, 0 to 10. Must be < window size.
 * @tparam[opt=0] int config.derivative Derivative order (0 for smoothing), 0 to 4. Must not be
 * greater than the polynomial order.
 * @tparam[opt=1.0] float config.time_step Time interval between samples for scaling derivatives,
 * greater than 0.
 * @tparam[opt=BOUNDARY_POLYNOMIAL] int config.boundary Boundary handling mode.
 * @treturn SavgolFilter A new filter object handle.
 * @raise Error if a setting is missing or not valid.
 * @usage
 * local sg = require("luaSGF")
 * local filter = sg.new({
 *   half_window = 5,
 *   poly_order = 2,
 *   boundary = sg.BOUNDARY_REFLECT
 * })
 */
static int luaSGF_savgol_create(lua_State *L) {
  SavgolConfig config;
  luaL_checktype(L, 1, LUA_TTABLE);
  lua_Integer half_window = util_int_field(L, "half_window", 1, 0);
  lua_Integer poly_order = util_int_field(L, "poly_order", 1, 0);
  lua_Integer derivative = util_int_field(L, "derivative", 0, 0);
  lua_Integer boundary = util_int_field(L, "boundary", 0,
					SAVGOL_BOUNDARY_POLYNOMIAL);
  lua_Number time_step = 1.0;
  if (lua_getfield(L, 1, "time_step") != LUA_TNIL) {
    int isnum;
    time_step = lua_tonumberx(L, -1, &isnum);
    luaL_argcheck(L, isnum, 1, "time_step must be a number");
  }
  lua_pop(L, 1);

  const char *msg = util_set_config(&config, half_window, poly_order,
				    derivative, time_step, boundary);
  luaL_argcheck(L, msg == NULL, 1, msg);

  // Allocate userdata to hold the pointer to our C structure
  SavgolFilter **ud = (SavgolFilter **)lua_newuserdata(L, sizeof(SavgolFilter *));
    
  // Initialize the filter using the core library
  *ud = savgol_create(&config);
    
  if (*ud == NULL) {
    return luaL_error(L, "luaSGF.new(): out of memory");
  }

  // Assign metatable for OOP-style methods and GC
  luaL_getmetatable(L, LUASGF_METATABLE);
  lua_setmetatable(L, -2);

  return 1;
}

/**
 * Frees the resources associated with the filter.
 * This method can be called manually to free memory immediately. If not called,
 * Lua's Garbage Collector will invoke it automatically when the filter object
 * is no longer referenced.
 * @function SavgolFilter:destroy
 * @usage
 * -- Manual destruction
 * filter:destroy()
 * 
 * -- After destroy, calling any method on the filter will raise an error.
 */
static int luaSGF_savgol_destroy(lua_State *L) {
  SavgolFilter **ud = (SavgolFilter **)luaL_checkudata(L, 1, LUASGF_METATABLE);
  if (*ud != NULL) {
    savgol_destroy(*ud);
    *ud = NULL; // Prevent double-free
  }
  return 0;
}

/*============================================================================
 * FILTERING
 *============================================================================*/
/**
 * Applies the filter to a table of data.
 * This method performs the filtering and returns a **new** table of the same 
 * length as the input. Boundary regions are handled according to the 
 * `boundary` mode set during construction (e.g., polynomial extrapolation, 
 * reflection, etc.).
 * 
 * @function SavgolFilter:apply
 * @tparam table data A Lua table (array-style) containing numeric values.
 * @treturn table A new table containing the filtered results.
 * @raise Error if the table is shorter than the filter window, contains holes (`nil`)
 * or values that are not numbers, or if memory allocation fails.
 * @usage
 * local filter = sg.new({half_window = 2, poly_order = 2})
 * local data = {1.1, 2.1, 1.9, 4.2, 3.8}
 * local result = filter:apply(data)
 * assert(#result == #data)
 */
static int luaSGF_savgol_apply(lua_State *L) {
  /* 1. Retrieve and validate the filter pointer */
  /* luaL_checkudata ensures the object is of our specific metatable type */
  SavgolFilter **ud = (SavgolFilter **)luaL_checkudata(L, 1, LUASGF_METATABLE);
  luaL_argcheck(L, *ud != NULL, 1, "filter has been destroyed");

  /* 2. Ensure second argument is a table */
  luaL_checktype(L, 2, LUA_TTABLE);
    
  /* 3. Get table length using Lua 5.4 raw length */
  size_t len = lua_rawlen(L, 2);
    
  /* 4. Check against filter window size */
  if (len < (size_t)(*ud)->window_size) {
    return luaL_error(L, "input table too short (min: %d, got: %d)", 
		      (*ud)->window_size, (int)len);
  }
  
  /* 5. Extract values from Lua table */
  float *in_data = util_read_data(L, 2, len);
  if (in_data == NULL) {
    return luaL_argerror(L, 2, lua_tostring(L, -1));
  }

  /* 6. Core calculation */
  float *out_data = (float *)lua_newuserdata(L, len * sizeof(float));
  if (savgol_apply(*ud, in_data, out_data, len) != 0) {
    return luaL_error(L, "savgol_apply failed");
  }

  /* 7. Create result table */
  util_push_data(L, out_data, len);
  return 1; /* One return value: the new table */
}

/**
 * Applies the filter returning only VALID output.
 * This method does not perform boundary extrapolation. It returns only those 
 * samples where the filter window was fully contained within the input data. 
 * As a result, the output table is shorter than the input table.
 *
 * **Output length** = `input_length - 2 * half_window`.
 *
 * @function SavgolFilter:apply_valid
 * @tparam table data Array-style table containing numeric values to be filtered.
 * @treturn table A new (shorter) table containing the valid filtered samples.
 * @raise Error if the input table is shorter than the filter window size, contains
 * holes (`nil`) or values that are not numbers, or if memory allocation fails.
 * @usage
 * -- With half_window = 5 the first and last 5 samples are discarded.
 * local filter = sg.new({half_window = 5, poly_order = 2})
 * local input = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11} -- length 11
 * local result = filter:apply_valid(input)
 * print(#result) -- Output: 1
 */
static int luaSGF_savgol_apply_valid(lua_State *L) {
  /* Retrieve filter pointer */
  SavgolFilter **ud = (SavgolFilter **)luaL_checkudata(L, 1, LUASGF_METATABLE);
  luaL_argcheck(L, *ud != NULL, 1, "filter has been destroyed");

  /* Ensure argument 2 is the input data table */
  luaL_checktype(L, 2, LUA_TTABLE);
  size_t in_len = lua_rawlen(L, 2);
    
  /* Calculate expected output length: L - 2*n */
  int hw = (*ud)->config.half_window;
    
  /* Boundary check: input must be at least one full window size */
  if (in_len < (size_t)(*ud)->window_size) {
    return luaL_error(L, "input table too short for 'valid' output (min: %d, got: %d)", 
		      (*ud)->window_size, (int)in_len);
  }
    
  size_t out_len = in_len - (2 * (size_t)hw);

  /* Step 1: Copy from Lua table to C input array */
  float *in_data = util_read_data(L, 2, in_len);
  if (in_data == NULL) {
    return luaL_argerror(L, 2, lua_tostring(L, -1));
  }
  
  /* Step 2: Execute core library function */
  /* According to header: returns samples written, or 0 on error */
  float *out_data = (float *)lua_newuserdata(L, out_len * sizeof(float));
  size_t written = savgol_apply_valid(*ud, in_data, in_len, out_data);
  if (written == 0) {
    return luaL_error(L, "savgol_apply_valid core execution failed");
  }
  
  /* Step 3: Create the shorter Lua table and populate with results */
  util_push_data(L, out_data, written);
  return 1; /* Return the result table */
}

/**
 * Direct filter calculation (Legacy API).
 * This function can be called as `sg.calc(...)` or directly as `sg(...)`.
 * It creates a temporary filter, processes the data, and returns the result.
 * 
 * @function calc
 * @tparam int half_window Half-window size (n), 1 to 32.
 * @tparam int poly_order Polynomial order (m), 0 to 10. Must be < window size.
 * @tparam int target_point Must be 0, other values are not supported.
 * @tparam int derivative Derivative order (0 for smoothing), 0 to 4.
 * @tparam table data Input signal as a Lua table (1-based indexing).
 * @treturn[1] table Filtered data as a new Lua table.
 * @treturn[1] nil If successful, the second return value is nil.
 * @treturn[2] nil If an error occurs, the first return value is nil.
 * @treturn[2] string An error message describing the failure.
 * @raise Error if an argument has the wrong type or if memory allocation fails.
 * @usage
 * local sg = require("luaSGF")
 * -- Using the explicit function:
 * local data = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11}
 * local result, err = sg.calc(5, 2, 0, 0, data)
 * 
 * -- Using the functional style (shorthand):
 * local result, err = sg(5, 2, 0, 0, data)
 */
static int luaSGF_calc(lua_State *L) {
  /* 
   * 1. Handle argument offset
   * If called as sg(hw, poly, ...), index 1 is the table 'sg'.
   * If called as sg.calc(hw, poly, ...), index 1 is 'hw'.
   */
  int offset = (lua_istable(L, 1) && lua_gettop(L) > 1) ? 1 : 0;

  /* 2. Extract and validate arguments using the offset */
  lua_Integer half_window  = luaL_checkinteger(L, 1 + offset);
  lua_Integer poly_order   = luaL_checkinteger(L, 2 + offset);
  lua_Integer target_point = luaL_checkinteger(L, 3 + offset);
  lua_Integer derivative   = luaL_checkinteger(L, 4 + offset);
  luaL_checktype(L, 5 + offset, LUA_TTABLE);

  SavgolConfig config;
  const char *msg = util_set_config(&config, half_window, poly_order,
				    derivative, 1.0,
				    SAVGOL_BOUNDARY_POLYNOMIAL);
  if (msg == NULL && target_point != 0) {
    msg = "target_point must be 0, other values are not supported";
  }
  size_t len = (size_t)lua_rawlen(L, 5 + offset);
  if (msg == NULL && len < (size_t)(2 * half_window + 1)) {
    msg = "Filter window size must not exceed data size.";
  }
  if (msg != NULL) {
    lua_pushnil(L);
    lua_pushstring(L, msg);
    return 2;
  }

  /* 3. Transfer Lua table to C array (using offset for the table index) */
  float *in_data = util_read_data(L, 5 + offset, len);
  if (in_data == NULL) {
    lua_pushnil(L);
    lua_insert(L, -2);  /* nil below the message */
    return 2;
  }
  float *out_data = (float *)lua_newuserdata(L, len * sizeof(float));

  /* 4. Perform calculation. No Lua call may raise an error in between. */
  SavgolFilter *filter = savgol_create(&config);
  int res = (filter != NULL) ? savgol_apply(filter, in_data, out_data, len) : -1;
  savgol_destroy(filter);
  if (res != 0) {
    lua_pushnil(L);
    lua_pushstring(L, "Internal filter execution failed.");
    return 2;
  }

  /* 5. Build result table */
  util_push_data(L, out_data, len);
  lua_pushnil(L); // No error message
  return 2;
}

/*============================================================================
 * REGISTRATION
 *============================================================================*/

static const struct luaL_Reg luaSGF_filter_methods[] = {
  {"__gc",    luaSGF_savgol_destroy},
  {"destroy", luaSGF_savgol_destroy},
  {"apply",   luaSGF_savgol_apply},
  {"apply_valid", luaSGF_savgol_apply_valid},
  {NULL, NULL}
};

static const struct luaL_Reg luaSGF_funcs[] = {
  {"new", luaSGF_savgol_create},
  {"calc", luaSGF_calc}, // Legacy direct call
  {NULL, NULL}
};

/**
 * @brief Main entry point for require("luaSGF")
 */
LUALIB_API int luaopen_luaSGF(lua_State *L) {
  // Create and setup the metatable for our userdata
  luaL_newmetatable(L, LUASGF_METATABLE);
  lua_pushvalue(L, -1);            // Duplicate metatable
  lua_setfield(L, -2, "__index");  // MT.__index = MT for method lookup
  luaL_setfuncs(L, luaSGF_filter_methods, 0);
  lua_pop(L, 1);                   // Pop metatable from stack

  // Create the library table
  luaL_newlib(L, luaSGF_funcs);

  // Create a metatable for the library table itself to support __call
  lua_newtable(L); 
  lua_pushcfunction(L, luaSGF_calc);
  lua_setfield(L, -2, "__call");
  lua_setmetatable(L, -2);
  
  // Register constants/enums
  lua_pushinteger(L, SAVGOL_BOUNDARY_POLYNOMIAL);
  lua_setfield(L, -2, "BOUNDARY_POLYNOMIAL");
  lua_pushinteger(L, SAVGOL_BOUNDARY_REFLECT);
  lua_setfield(L, -2, "BOUNDARY_REFLECT");
  lua_pushinteger(L, SAVGOL_BOUNDARY_PERIODIC);
  lua_setfield(L, -2, "BOUNDARY_PERIODIC");
  lua_pushinteger(L, SAVGOL_BOUNDARY_CONSTANT);
  lua_setfield(L, -2, "BOUNDARY_CONSTANT");

  // Set version info
  lua_pushliteral(L, LUASGF_VERSION);
  lua_setfield(L, -2, "_VERSION");
    
  return 1;
}

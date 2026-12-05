#include "stdafx.h"
#include "object/MCBrainParameters.h"
#include "lib/MCFitIniFile.h"

namespace
{
    /// <summary>A cell's MemType and a static's Type: an integer, a real, integers, reals (the values' alternatives).</summary>
    constexpr int32_t IntegerType = 0;
    constexpr int32_t RealType = 1;
    constexpr int32_t IntegersType = 2;
    constexpr int32_t RealsType = 3;
    static_assert(std::is_same_v<std::variant_alternative_t<IntegerType, decltype(MCBrainCell::Value)>, int32_t> &&
                  std::is_same_v<std::variant_alternative_t<RealType, decltype(MCBrainCell::Value)>, float>);
    static_assert(
        std::is_same_v<std::variant_alternative_t<IntegersType, decltype(MCBrainStatic::Value)>,
                       std::vector<int32_t>> &&
        std::is_same_v<std::variant_alternative_t<RealsType, decltype(MCBrainStatic::Value)>, std::vector<float>>);

    /// <summary>The original's results for a cell of an unknown MemType and a static of an unknown Type.</summary>
    constexpr int32_t UnknownMemType = 0x29a;
    constexpr int32_t UnknownStaticType = 0x29b;

    /// <summary>
    /// <paramref name="value"/> as the shortest text that reads back as it, its exponent's sign and leading zeros left out
    /// ("1e8", "1.5e-5"), so it's no longer than the text it was read from: an array's element has to fit the nine
    /// characters MCFitIniFile reads of each.
    /// </summary>
    std::string RealText(float value)
    {
        std::string text = std::format("{}", value);
        const size_t exponent = text.find('e');

        if (exponent == std::string::npos)
        {
            return text;
        }

        size_t digits = exponent + 1;

        if (text[digits] == '+')
        {
            text.erase(digits, 1);
        }
        else if (text[digits] == '-')
        {
            digits++;
        }

        // Its last digit stays.
        while (digits + 1 < text.size() && text[digits] == '0')
        {
            text.erase(digits, 1);
        }

        return text;
    }

    /// <summary>A value's text: an integer's in decimal, a real's as <see cref="RealText"/>.</summary>
    std::string ValueText(int32_t value)
    {
        return std::format("{}", value);
    }

    std::string ValueText(float value)
    {
        return RealText(value);
    }

    /// <summary>Value <paramref name="value"/>'s line, its type's tag before it.</summary>
    template <typename T> std::string ValueLine(T value)
    {
        return std::format("{} Value = {}\n", std::same_as<T, float> ? "f" : "l", ValueText(value));
    }

    /// <summary>
    /// The lines of array <paramref name="values"/>: its count, then its values a line each (a long array overruns the
    /// reader's lines).
    /// </summary>
    template <typename T> std::string ArrayLines(const std::vector<T>& values)
    {
        std::string text = std::format("l NumValues = {}\n{}[{}] Values =\n", values.size(),
                                       std::same_as<T, float> ? "f" : "l", values.size());

        for (const T value : values)
        {
            text += std::format("{},\n", ValueText(value));
        }

        return text;
    }

    /// <summary>
    /// Reads the current static's array ("Values") into <paramref name="variable"/>, <paramref name="numValues"/> long (the
    /// original's buffer: as many as the entry has, the rest 0); 0, or the reader's error.
    /// </summary>
    template <typename T> int32_t ReadArrayValues(MCFitIniFile& brainFile, int32_t numValues, MCBrainStatic& variable)
    {
        std::vector<T> values(static_cast<size_t>(std::max(numValues, 0)));

        if (const MCFitResult<uint32_t> result = brainFile.ReadArray<T>("Values", values); !result.has_value())
        {
            return std::to_underlying(result.error());
        }

        variable.Value = std::move(values);
        return 0;
    }
}

MCBrainParametersRead MCReadBrainParameters(MCFitIniFile& brainFile, int32_t warriorId)
{
    MCBrainParametersRead read;
    const std::string blockName = std::format("Warrior{}", warriorId);

    if (const int32_t result = brainFile.SeekBlock(blockName); result != 0)
    {
        read.Result = result;
        return read;
    }

    MCBrainParameters& parameters = read.Parameters.emplace();
    MCFitReader entries(brainFile);
    int32_t numCells = 0;
    int32_t numStaticVars = 0;
    entries.Value("NumCells", numCells);
    entries.Value("NumStaticVars", numStaticVars);

    if (entries.Failed())
    {
        read.Result = std::to_underlying(entries.Error());
        return read;
    }

    for (int32_t i = 0; i < numCells; i++)
    {
        if (const int32_t result = brainFile.SeekBlock(std::format("{}Cell{}", blockName, i)); result != 0)
        {
            read.Result = result;
            return read;
        }

        MCBrainCell cell;
        int32_t memType = 0;
        entries.Value("Cell", cell.Cell);
        entries.Value("MemType", memType);

        if (entries.Failed())
        {
            read.Result = std::to_underlying(entries.Error());
            return read;
        }

        if (memType == IntegerType)
        {
            int32_t value = 0;
            entries.Value("Value", value);
            cell.Value = value;
        }
        else if (memType == RealType)
        {
            float value = 0.0f;
            entries.Value("Value", value);
            cell.Value = value;
        }
        else
        {
            read.Result = UnknownMemType;
            return read;
        }

        if (entries.Failed())
        {
            read.Result = std::to_underlying(entries.Error());
            return read;
        }

        parameters.Cells.push_back(cell);
    }

    for (int32_t i = 0; i < numStaticVars; i++)
    {
        if (const int32_t result = brainFile.SeekBlock(std::format("{}Static{}", blockName, i)); result != 0)
        {
            read.Result = result;
            return read;
        }

        MCBrainStatic variable;
        int32_t type = 0;
        entries.Value("type", type);
        entries.Value("Name", variable.Name);

        if (entries.Failed())
        {
            read.Result = std::to_underlying(entries.Error());
            return read;
        }

        if (type == IntegerType)
        {
            int32_t value = 0;
            entries.Value("Value", value);
            variable.Value = value;
        }
        else if (type == RealType)
        {
            float value = 0.0f;
            entries.Value("Value", value);
            variable.Value = value;
        }
        else if (type == IntegersType || type == RealsType)
        {
            int32_t numValues = 0;
            entries.Value("NumValues", numValues);

            if (entries.Failed())
            {
                read.Result = std::to_underlying(entries.Error());
                return read;
            }

            if (const int32_t result = type == IntegersType ? ReadArrayValues<int32_t>(brainFile, numValues, variable)
                                                            : ReadArrayValues<float>(brainFile, numValues, variable);
                result != 0)
            {
                read.Result = result;
                return read;
            }
        }
        else
        {
            read.Result = UnknownStaticType;
            return read;
        }

        if (entries.Failed())
        {
            read.Result = std::to_underlying(entries.Error());
            return read;
        }

        parameters.Statics.push_back(std::move(variable));
    }

    return read;
}

std::string MCBrainParametersText(const MCBrainParameters& parameters, int32_t warriorId)
{
    std::string text = std::format("[Warrior{}]\nl NumCells = {}\nl NumStaticVars = {}\n\n", warriorId,
                                   parameters.Cells.size(), parameters.Statics.size());

    for (size_t i = 0; i < parameters.Cells.size(); i++)
    {
        const MCBrainCell& cell = parameters.Cells[i];
        text += std::format("[Warrior{}Cell{}]\nl Cell = {}\nl MemType = {}\n", warriorId, i, cell.Cell,
                            cell.Value.index());
        text += std::visit([](auto value) { return ValueLine(value); }, cell.Value);
        text += '\n';
    }

    for (size_t i = 0; i < parameters.Statics.size(); i++)
    {
        const MCBrainStatic& variable = parameters.Statics[i];
        text += std::format("[Warrior{}Static{}]\nl Type = {}\nst Name = \"{}\"\n", warriorId, i,
                            variable.Value.index(), variable.Name);

        if (const auto* values = std::get_if<std::vector<int32_t>>(&variable.Value))
        {
            text += ArrayLines(*values);
        }
        else if (const auto* reals = std::get_if<std::vector<float>>(&variable.Value))
        {
            text += ArrayLines(*reals);
        }
        else if (const auto* integer = std::get_if<int32_t>(&variable.Value))
        {
            text += ValueLine(*integer);
        }
        else
        {
            text += ValueLine(std::get<float>(variable.Value));
        }

        text += '\n';
    }

    return text;
}

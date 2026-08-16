#!/bin/bash

# Define the current directory for results storage (Argument 1)
CURR_DIR=$1
# Define the parent directory containing log subfolders (Argument 2)
PARENT_DIR=$2

# Check if the directory is provided and exists
if [[ -z "$PARENT_DIR" || ! -d "$PARENT_DIR" ]]; then
    echo "Usage: $0 <current_directory_for_results> <parent_directory_of_logs>"
    exit 1
fi

# Get the parent directory name (basename) and current date-time
PARENT_DIR_NAME=$(basename "$PARENT_DIR")
CURRENT_DATETIME=$(date "+%Y%m%d_%H")

# Create results directory structure
mkdir -p ${CURR_DIR}/results_final/${HOSTNAME}

# Define the output CSV file name
OUTPUT_FILE="${CURR_DIR}/results_final/${HOSTNAME}/${CURRENT_DATETIME}_${PARENT_DIR_NAME}_data.csv"
SUMMARY_FILE="${CURR_DIR}/results_final/summary_${HOSTNAME}.csv"
echo "Output file: $OUTPUT_FILE"

# --- METRIC LISTS ---
pattern_list=(
    "AVG_PAGE_WALK_LATENCY"
    "cumulative IPC"
    "STLB TOTAL.*ACCESS"
    "STLB TOTAL.*MISS"
    "STLB ISTLB.*ACCESS" 
    "STLB ISTLB.*MISS"  
    "STLB DSTLB.*ACCESS" 
    "STLB DSTLB.*MISS"  
    "LLC LOAD.*ACCESS"
    "LLC LOAD.*HIT"
)
header_names=(
    "ROI_AVG_PAGE_WALK_LATENCY"
    "Cumulative_IPC"
    "STLB_TOTAL_ACCESS"
    "STLB_TOTAL_MISS"
    "ISTLB_ACCESS"
    "ISTLB_MISS"
    "DSTLB_ACCESS"
    "DSTLB_MISS"
    "LLC_LOAD_ACCESS"
    "LLC_LOAD_HIT"
    "STLB_MPKI"
    "LLC_LOAD_HIT_RATE"
)
HEADER_METRICS=$(IFS=,; echo "${header_names[*]}")
echo "Benchmark,Binary,Sim_Time,${HEADER_METRICS}" > "$OUTPUT_FILE"

# --- MAIN LOOP ---

counter=0

# Use 'find' to robustly iterate only over sub-directories in PARENT_DIR
find "$PARENT_DIR" -maxdepth 1 -mindepth 1 -type d -print0 | while IFS= read -r -d $'\0' SUBDIR_PATH; do
    
    extracted_values=()
    raw_metrics=()

    # Determine the full path to the log file
    FILE=$(ls "${SUBDIR_PATH}/"*.log 2>/dev/null)

    # Skip if no log file is found
    if [[ -z "$FILE" ]]; then
        echo "Warning: No log file found in ${SUBDIR_PATH}. Skipping."
        continue
    fi

    # 1. Extract and Simplify Benchmark Name
    
    # Get the directory name (e.g., ligra_BC.com-lj...-champsim-no_bypass)
    BENCHMARK_NAME_FULL=$(basename "$SUBDIR_PATH")
    
    # 2. Remove the trailing '-champsim-...' suffix from the directory name
    TRACE_NAME_PREFIX=$(echo "$BENCHMARK_NAME_FULL" | sed -E 's/(-champsim-.*)$//')
    
    # --- LIGRA OPTIMIZATION ---
    # 1. Explicitly remove 'ligra_' from the start.
    CLEAN_PREFIX=$(echo "$TRACE_NAME_PREFIX" | sed 's/^ligra_//')
    
    # 2. Extract the first word remaining (the benchmark name) by taking the string up to the first dot.
    BENCHMARK_NAME=$(echo "$CLEAN_PREFIX" | cut -d. -f1)
    # ---------------------------
    
    extracted_values+=("$BENCHMARK_NAME")

    # 2. Extract Binary Name
    EXTRACTED=${FILE##*-}
    BIN=${EXTRACTED%.log} 
    extracted_values+=("$BIN")

    # 3. Extract Simulation Time
    LAST_LINE=$(grep --text "Simulation time:" "$FILE" | tail -n 1)
    SIM_TIME=$(echo "$LAST_LINE" | grep -oP 'Simulation time: \K.*(?=\))')
    SIM_TIME=${SIM_TIME:-"N/A"}
    extracted_values+=("$SIM_TIME")

    # --- RAW METRIC EXTRACTION (with defaulting to 0) ---
    
    # 1. AVG_PAGE_WALK_LATENCY (decimal number)
    LINE=$(grep -oP --text "AVG_PAGE_WALK_LATENCY: \K[0-9.]+" "$FILE" | tail -n 1)
    AVG_WALK_LATENCY=${LINE:-0}
    raw_metrics+=("$AVG_WALK_LATENCY")
    
    # 2. cumulative IPC (decimal number)
    LINE=$(grep -oP --text "cumulative IPC: \K[0-9.]+" "$FILE" | tail -n 1)
    CUMULATIVE_IPC=${LINE:-0}
    raw_metrics+=("$CUMULATIVE_IPC")

    # 3-10. Loop for the remaining 8 standard patterns (integer number)
    for i in {2..9}; do
        pattern=${pattern_list[i]}
        LINE=$(grep -oP --text "$pattern:\s*\K[0-9]+" "$FILE" | tail -n 1)
        LINE=${LINE:-0}
        raw_metrics+=("$LINE")
    done
    
    # --- CALCULATION SECTION (using bc) ---
    
    STLB_MISS_VAL=${raw_metrics[3]}
    LLC_ACCESS_VAL=${raw_metrics[8]}
    LLC_HIT_VAL=${raw_metrics[9]}
    
    # Calculate STLB MPKI: STLB_MISS / 200000 
    STLB_MPKI=$(echo "scale=4; $STLB_MISS_VAL / 200000" | bc)
    
    # Calculate LLC LOAD HIT RATE: (LLC_HIT / LLC_ACCESS) * 100
    if [[ "$LLC_ACCESS_VAL" -gt 0 ]]; then
        LLC_HIT_RATE=$(echo "scale=4; ($LLC_HIT_VAL / $LLC_ACCESS_VAL) * 100" | bc)
    else
        LLC_HIT_RATE="0.0000"
    fi
    
    # --- CRITICAL FILTER: SKIP ROWS WITH ZERO/MISSING IPC ---
    if (( $(echo "$CUMULATIVE_IPC == 0" | bc -l) )); then
        echo "Skipping ${BENCHMARK_NAME_FULL}: Cumulative_IPC is zero or missing. Data considered undefined."
        continue
    fi

    # --- FINAL COMPOSITION ---
    extracted_values+=("${raw_metrics[@]}")
    extracted_values+=("$STLB_MPKI")
    extracted_values+=("$LLC_LOAD_HIT_RATE")

    echo "$(IFS=,; echo "${extracted_values[*]}")" >> "$OUTPUT_FILE"

    ((counter++))
done

# --- SUMMARY COUNT ---
total_count=$(find "$PARENT_DIR" -maxdepth 1 -mindepth 1 -type d | wc -l)
completed_count=$(grep -ilr --text "ChampSim completed all CPUs" "$PARENT_DIR" 2>/dev/null | wc -l)
deadlock_count=$(grep -ilr --text "Deadlock" "$PARENT_DIR" 2>/dev/null | wc -l)

echo "$PARENT_DIR_NAME, $total_count, $completed_count, $deadlock_count" >> "$SUMMARY_FILE"

echo "-----------------------------------------------------------"
echo "Extraction completed. Results saved in $OUTPUT_FILE."
echo "Successful Sim count:$completed_count"
echo "Deadlock Sim count:$deadlock_count"
echo "-----------------------------------------------------------"
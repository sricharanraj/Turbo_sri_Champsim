#!/bin/bash

# Example:
# ./run_sim_1C.sh dpc3_test.list 1C_16WLLC 00_run 5

# single-core homogeneous runs

# Record the start time (date and time) and the timestamp for logging
START_TIME=$(date +%s)
START_TIMESTAMP=$(date "+%Y-%m-%d, %H:%M:%S")

# Export LD Library path for DRAMSim3
# export LD_LIBRARY_PATH="/home/tejeshwar/acad/work/champsim/CADSL_Tejeshwar_ChampsimDramSim3_Rowhammer/dramsim3:$LD_LIBRARY_PATH"

# Variables
repo=$PWD
input="$repo/sim_list/$1"            # List of traces to run
binary=$2                            # Name of the binary file
ldr=$3                               # Path to the log files storage directory
num_concur_threads=$4                # Number of concurrent trace simulations
n_warm=$5                            # Warmup instructions in millions
n_sim=$6                             # Total simulation instructions in millions
TRACE_DIR=$7                         # Path to the directory containing traces
comment="${8:-}"                     # Use an empty string if comment is not provided
count=0                              # Counter for running simulations (initialized to 0)
# rst="$repo/../../tej_rowhammer_result/$folder"
bin="$repo/bin/$binary"              # Absolute path to binary

# #TEJ Checking if simulation is already done and then rerunning it. Keep the count of rerun and total run
completed_count=0
rerun_count=0
total_count=0

# Print paths
echo "Repo  : $repo"
echo "Ldr   : $ldr"
# echo "Result: $rst"
echo "Trace : $TRACE_DIR"
echo "bin   : $bin"

# Check if required arguments are provided
if [[ -z $1 || -z $2 || -z $3 || -z $4 || -z $5 || -z $6 || -z $7 ]]; then
    echo "Usage: $0 <trace_list> <binary> <log_dir> <num_concur_threads> <n_warm> <n_sim> <TRACE_DIR> [comment]"
    exit 1
fi

# Validate input file existence
if [[ ! -f $input ]]; then
    echo "Error: Trace list file '$input' does not exist."
    exit 1
fi

# Validate binary existence
if [[ ! -f $bin ]]; then
    echo "Error: Binary file '$bin' does not exist."
    exit 1
fi

# Validate number of concurrent threads
if ! [[ $num_concur_threads =~ ^[1-9][0-9]?$ ]]; then
    echo "Enter a number between 1 and 99"
    exit 1
fi

# Validate n_warm and n_sim are positive integers
if ! [[ $n_warm =~ ^[1-9][0-9]*$ ]] || ! [[ $n_sim =~ ^[1-9][0-9]*$ ]]; then
    echo "n_warm and n_sim must be positive integers."
    exit 1
fi

# Validate TRACE_DIR existence
if [[ ! -d $TRACE_DIR ]]; then
    echo "Error: Trace directory '$TRACE_DIR' does not exist."
    exit 1
fi

# Log the start timestamp, execution time, and input arguments to a log file (append)
LOG_FILE="execution_time_${HOSTNAME}.csv"
echo -n "$START_TIMESTAMP, $ldr, " >> $LOG_FILE

# Make folders for new log files
# mkdir -p "$ldr" "$rst"
mkdir -p "$ldr"

# Change to ldr for stats dumping
cd "$ldr" || { echo "Error: Could not change directory to $ldr"; exit 1; }

# Process each trace in the list
while IFS= read -r file || [[ -n $file ]]; do
    # Extract trace name
    base_name="$(basename "$file")" # Extracting file name from path
    base_name="${base_name%.*}"     # Removing extension after last dot

    trace_name="${base_name%.*}"    # Removing second extension after dot

    echo "Processing trace: $trace_name"

    # Debug Print 
    # echo "File Name: $file"

    # Create directory for trace simulation
    mkdir -p "$trace_name"
    cd "$trace_name" || { echo "Error: Could not change directory to $trace_name"; exit 1; }

    if grep -q "ChampSim completed all CPUs" *.log 2>/dev/null; then
        echo "Run successfull hence rerun not needed."
        completed_count=$((completed_count + 1))
    else
        echo "Rerunning the Simulation: $trace_name"
        # Run simulation
        time "$bin" --warmup_instructions "${n_warm}000000" --simulation_instructions "${n_sim}000000" \
            "$TRACE_DIR/$file" 2>&1 | tee "./${trace_name}-${binary}.log" &
        
        rerun_count=$((rerun_count+1))
        # Increment count
        count=$((count + 1))
        echo "Running simulations: $count"
    fi

    # Debug
    # sleep 10 &

    total_count=$((total_count+1))
    echo "Total Count Current value: $total_count"

    # Return to parent directory
    cd ../ || { echo "Error: Could not return to parent directory"; exit 1; }

    # Control concurrent simulations
    if [[ $count -ge $num_concur_threads ]]; then
        # Wait for one background process to finish
        wait -n
        count=$((count - 1))
    fi
done < "$input"

# Wait for all background processes to finish
echo "------------------------------------------------------------------------------"
echo "Waiting for all simulations to finish..."
wait

echo "All simulations completed successfully!"
echo "Already Completed  : $completed_count"
echo "Rerun sims         : $rerun_count"
echo "Total sims fired   : $total_count"
echo "------------------------------------------------------------------------------"
cd "$ldr"
echo "Log files stored in: $ldr"
success_count=$(grep -ir --text "ChampSim completed all CPUs" | wc -l)
echo "Successful Simulation Count: $success_count"
dead_count=$(grep -irl --text "DEADLOCK" | wc -l)
echo "Deadlock Simulation Count: $dead_count"
grep -irl --text "DEADLOCK"
echo "------------------------------------------------------------------------------"

cd "$repo" || exit

# Record the end time
END_TIME=$(date +%s)

# Calculate elapsed time in seconds
ELAPSED_TIME=$(( END_TIME - START_TIME ))

# Format elapsed time as hrs:min:ss
HOURS=$(( ELAPSED_TIME / 3600 ))
MINUTES=$(( (ELAPSED_TIME % 3600) / 60 ))
SECONDS=$(( ELAPSED_TIME % 60 ))

# Print formatted time
EXECUTION_TIME=$(printf "%02d:%02d:%02d" $HOURS $MINUTES $SECONDS)

echo "Execution Time: $EXECUTION_TIME"

echo "$EXECUTION_TIME, sim_1C, $1, $binary, $4, ${n_warm}M, ${n_sim}M, $rerun_count, $total_count, $success_count, $dead_count, $ldr,  $comment" >> $LOG_FILE

# Print to terminal as well
echo "Script execution logged in $LOG_FILE"

import matplotlib.pyplot as plt
from matplotlib.ticker import AutoMinorLocator, NullLocator
import pandas as pd
import argparse
import json
import os
import sys

def plot_chart(config):
    # Load data
    df = pd.read_csv(config['file'])

    # Extract x and y values
    x_values = df[config['x_category']]
    y_data = [df[col] for col in config['y_categories']]
    num_categories = len(y_data)

    bar_width = 0.8 / num_categories

    # If x-values are grouped by some category names
    draw_arrows = config.get('draw_arrows', False)
    if draw_arrows:
        if 'category_heading' not in config:
            sys.exit("Error: 'category_heading' must be provided in the configuration when 'draw_arrows' is True.")
        category_heading = config['category_heading']
        types = df[category_heading].tolist()
    else:
        types = ['Default'] * len(x_values)

    # Identify suite boundaries and assign shifted x positions with gaps
    unique_types = []
    boundaries = []
    x_pos_map = []
    current_pos = 0
    last_type = None

    for idx, t in enumerate(types):
        if t != last_type:
            if last_type is not None:
                boundaries[-1].append(idx - 1)
                current_pos += 1  # Add 1 unit gap between suites
            boundaries.append([idx])
            unique_types.append(t)
            last_type = t
        x_pos_map.append(current_pos)
        current_pos += 1
    if category_prefix := config.get('category_prefix', ''):
        unique_types = [f"{category_prefix}{uqt}" for uqt in unique_types]
    boundaries[-1].append(len(types) - 1)

    # Adjust all bar positions based on x_pos_map
    base_positions = x_pos_map
    positions = [base_positions]
    for i in range(1, num_categories):
        positions.append([x + bar_width for x in positions[i - 1]])

    # Create figure
    plt.figure(figsize=tuple(config.get('size', [8, 5])))
    ax = plt.subplot()

    # Plot bars
    colors = config.get('colors', ['#ff851b', '#001f3f', '#2962ff', '#ffa600', '#6a0dad', "#00ff2f", "#000000"])
    for i, (pos, y_vals) in enumerate(zip(positions, y_data)):
        color = colors[i % len(colors)]
        ax.bar(pos, y_vals, color=color, width=bar_width,
               edgecolor='black', label=config['y_categories'][i])

    # Axis settings
    tick_positions = [r + bar_width * (num_categories / 2 - 0.5) for r in base_positions]
    ax.set_xticks(tick_positions)
    if x_prefix := config.get('x_prefix', ''):
        x_values = [f"{x_prefix}{x}" for x in x_values]
    ax.set_xticklabels(x_values, fontsize=12, rotation=config.get('x_rotation', 0), ha=config.get('x_label_ha', 'center'))

    ax.set_xlabel(config.get('x_label', ''), fontsize=15)
    ax.set_ylabel(config.get('y_label', ''), fontsize=15)

    # Legend
    legend = ax.legend(prop={'size': 15},
              ncol=config.get('legend_ncol', len(config['y_categories'])),
              loc='lower center', bbox_to_anchor=(config.get('legend_x_anchor', 0.5), 1.03),
              frameon=True, borderaxespad=0., columnspacing=0.8, handletextpad=0.5)
    legend.get_frame().set_facecolor('white')
    legend.get_frame().set_edgecolor('black')
    legend.get_frame().set_linewidth(0.75)

    # Grid
    ax.yaxis.grid(which='major', linestyle='--', linewidth='0.85', color='gray', alpha=0.85)
    ax.yaxis.grid(which='minor', linestyle=':', linewidth=0.7, color='gray', alpha=0.7)
    # Enable only y-axis minor ticks
    ax.yaxis.set_minor_locator(AutoMinorLocator(n=2))  # enables minor ticks only for y
    ax.xaxis.set_minor_locator(NullLocator())  # disable x minor ticks if matplotlib adds them automatically

    # Customize y-ticks
    for tick in ax.get_yticklabels():
        tick.set_fontsize(15)

    # Set y-axis limits
    ax.set_ylim(bottom=config.get('ymin', None), top=config.get('ymax', None))

    # Draw double arrows and labels
    if draw_arrows:
        y_arrow = config.get('arrow_ypos', 0.55)
        for (start, end), suite_name in zip(boundaries, unique_types):
            x_start = tick_positions[start]-config.get('category_label_offset',1)*bar_width
            x_end = tick_positions[end]+config.get('category_label_offset',1)*bar_width
            x_mid = (x_start + x_end) / 2
            ax.annotate(
                '', xy=(x_start, y_arrow), xytext=(x_end, y_arrow),
                arrowprops=dict(arrowstyle='<->', linewidth=1.5, color='black'),
                annotation_clip=False
            )
            ax.text(x_mid, y_arrow - 0.01, suite_name,
                    ha='center', va='top', fontsize=15)
    
    # Any additional label or text specfied in the config
    # if 'additional_label' in config:
    #     ax.text(*config.get('additional_label_position', [0.93, 1.05]), config['additional_label'], transform=ax.transAxes,
    #         fontsize=15, ha='left', va='bottom')
    # Any additional label or text specified in the config
    if 'additional_label' in config:
        ax.text(
            *config.get('additional_label_position', [0.91, 1.07]),
            config['additional_label'],
            transform=ax.transAxes,
            fontsize=15,
            ha='left',
            va='bottom',
            bbox=dict(
                boxstyle='round,pad=0.3',   # rounded rectangle with some padding
                facecolor='white',          # background color
                edgecolor='black',          # border color
                linewidth=0.8               # border thickness
            )
        )

    # === Original Commented Section ===
    # target_app = 'LIB'
    # for i, app in enumerate(x_values):
    #     if app == target_app:
    #         ax.text(r2[i] - 0.8*bar_width, 1.33, f'{rrrp[i]:.2f}', ha='right', va='bottom', fontname='EB Garamond', fontsize=20)
    #         ax.text(r2[i] + 5.8*bar_width, 1.33, f'{sota[i]:.2f}', ha='right', va='bottom', fontname='EB Garamond', fontsize=20)

    # target_app = 'NW'
    # for i, app in enumerate(x_values):
    #     if app == target_app:
    #         ax.text(r2[i] + 5.8*bar_width, 1.33, f'{sota[i]:.2f}', ha='right', va='bottom', fontname='EB Garamond', fontsize=20)

    # Save output
    if not draw_arrows:
        plt.tight_layout()
    plt.savefig(f"{config['output']}.pdf", bbox_inches='tight', dpi=300)
    plt.savefig(f"{config['output']}.png", bbox_inches='tight', dpi=300)
    plt.close()


def main():
    parser = argparse.ArgumentParser(description='Generate multiple bar charts from JSON configuration.')
    parser.add_argument('--config', help='Path to JSON configuration file (default: plot_config.json)')
    args = parser.parse_args()

    config_path = args.config if args.config else 'plot_config.json'

    if not os.path.exists(config_path):
        sys.exit(f"Error: Configuration file not found. Provide a config file with --config or ensure 'plot_config.json' is present in the current directory.")

    with open(config_path, 'r') as f:
        config_data = json.load(f)

    for plot_config in config_data['plots']:
        plot_chart(plot_config)

if __name__ == '__main__':
    main()
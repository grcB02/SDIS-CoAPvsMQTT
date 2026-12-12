#!/usr/bin/env python3
"""
plot_memoria_broker.py - Lê o CSV gerado em Logs_MQTT/memoria_broker_mqtt.csv
e gera o gráfico 3D + mapa de calor 2D.
"""

import argparse
import os
import numpy as np
import pandas as pd
import matplotlib.pyplot as plt
from matplotlib import cm


METRICAS_LABELS = {
    "rss_pico_kb": ("RSS Pico (KB)", "Memória RSS Pico no Broker (KB)"),
    "rss_medio_kb": ("RSS Médio (KB)", "Memória RSS Média no Broker (KB)"),
    "rss_pico_mb": ("RSS Pico (MB)", "Memória RSS Pico no Broker (MB)"),
    "delta_rss_kb": ("Delta RSS Pico (KB)", "Incremento de Memória RSS no Broker (KB)"),
}


def default_csv_path():
    if os.path.exists("../Logs_MQTT/memoria_broker_mqtt.csv"):
        return "../Logs_MQTT/memoria_broker_mqtt.csv"
    return "Logs_MQTT/memoria_broker_mqtt.csv"


def default_out_path():
    if os.path.isdir("../Logs_MQTT"):
        return "../Logs_MQTT/grafico_memoria_broker_3d.png"
    return "grafico_memoria_broker_3d.png"


def main():
    parser = argparse.ArgumentParser(description="Gera gráfico 3D da memória do broker a partir do CSV")
    parser.add_argument("--input", default=default_csv_path(), help="Ficheiro CSV de entrada")
    parser.add_argument("--metrica", choices=list(METRICAS_LABELS.keys()), default="rss_pico_kb",
                        help="Coluna de memória a representar no eixo vertical Z")
    parser.add_argument("--tipo", choices=["superficie", "barras"], default="superficie",
                        help="Tipo de gráfico 3D: 'superficie' ou 'barras'")
    parser.add_argument("--output", default=default_out_path(), help="Imagem de saída")
    args = parser.parse_args()

    df = pd.read_csv(args.input)
    col_excel, titulo_z = METRICAS_LABELS[args.metrica]

    pivot = df.pivot(index="Recetores (M)", columns="Clientes (N)", values=col_excel)
    clientes_vals = pivot.columns.to_numpy(dtype=float)
    recetores_vals = pivot.index.to_numpy(dtype=float)
    X, Y = np.meshgrid(clientes_vals, recetores_vals)
    Z = pivot.to_numpy(dtype=float)

    qos = int(df["QoS"].iloc[0])
    payload = int(df["Payload (B)"].iloc[0])

    fig = plt.figure(figsize=(14, 6))

    ax1 = fig.add_subplot(1, 2, 1, projection="3d")
    if args.tipo == "superficie":
        surf = ax1.plot_surface(X, Y, Z, cmap=cm.viridis, edgecolor="k", linewidth=0.4, alpha=0.9)
        ax1.scatter(X, Y, Z, color="red", s=18, depthshade=False)
        fig.colorbar(surf, ax=ax1, shrink=0.55, pad=0.1, label=col_excel)
    else:
        dx = np.full_like(X, 0.6)
        dy = np.full_like(Y, 0.6)
        z_min = max(0, Z.min() * 0.9)
        dz = Z - z_min
        colors = cm.viridis((Z - Z.min()) / (Z.max() - Z.min() + 1e-9))
        ax1.bar3d(X.ravel() - dx.ravel() / 2, Y.ravel() - dy.ravel() / 2, z_min,
                  dx.ravel(), dy.ravel(), dz.ravel(), color=colors.reshape(-1, 4), shade=True)

    ax1.set_xlabel("Nº de Clientes (Emissores)", labelpad=10)
    ax1.set_ylabel("Nº de Recetores (Subscritores)", labelpad=10)
    ax1.set_zlabel(col_excel, labelpad=10)
    ax1.set_xticks(clientes_vals)
    ax1.set_yticks(recetores_vals)
    ax1.set_title(f"{titulo_z}\n(QoS {qos} | Payload {payload} B)", fontsize=11, fontweight="bold")

    ax2 = fig.add_subplot(1, 2, 2)
    im = ax2.imshow(Z, cmap="YlGnBu", origin="lower", aspect="auto")
    ax2.set_xticks(range(len(clientes_vals)))
    ax2.set_xticklabels([int(c) for c in clientes_vals])
    ax2.set_yticks(range(len(recetores_vals)))
    ax2.set_yticklabels([int(r) for r in recetores_vals])
    ax2.set_xlabel("Nº de Clientes (Emissores)")
    ax2.set_ylabel("Nº de Recetores (Subscritores)")
    ax2.set_title(f"Mapa de Calor: {col_excel}", fontsize=11, fontweight="bold")
    fig.colorbar(im, ax=ax2, shrink=0.8, label=col_excel)

    for i in range(len(recetores_vals)):
        for j in range(len(clientes_vals)):
            val = Z[i, j]
            cor_txt = "white" if val > (Z.min() + Z.max()) / 2 else "black"
            ax2.text(j, i, f"{val:.0f}", ha="center", va="center", color=cor_txt, fontsize=8, fontweight="bold")

    plt.tight_layout()
    plt.savefig(args.output, dpi=300)
    print(f"[OK] Gráfico guardado em '{args.output}'")
    plt.show()


if __name__ == "__main__":
    main()

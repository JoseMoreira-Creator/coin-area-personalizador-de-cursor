# COIN AREA Personalizador de Cursor

Aplicativo desktop para gerenciamento e personalização de temas de cursor
no Linux, desenvolvido em C++ com GTK3 e Xcursor.

## Funcionalidades

- Descoberta e seleção de temas de cursor instalados.
- Pré-visualização de cursores estáticos e animados.
- Controle da velocidade das animações Xcursor.
- Ajuste do tamanho do cursor.
- Navegação entre temas por botões de anterior e próximo.
- Importação de temas a partir de pastas.
- Importação de arquivos TAR.GZ, TGZ, TAR, ZIP e GZ.
- Tratamento seguro de links simbólicos internos nos arquivos TAR.
- Aplicação dos temas ao ambiente gráfico.
- Interface compacta e redimensionável.

## Tecnologias

- C++17
- GTK3
- Xcursor
- GLib
- Python 3

## Dependências de compilação

- g++
- pkg-config
- libgtk-3-dev
- libxcursor-dev
- libx11-dev
- Python 3

## Compilação

```bash
g++ -std=c++17 -O2 -Wall -Wextra \
    personalizador_cursor.cpp \
    -o coinarea-personalizador-cursor \
    $(pkg-config --cflags --libs gtk+-3.0) \
    -lXcursor -lX11
```

## Importação de temas

O auxiliar `importar_tema_seguro.py` trata os arquivos compactados.
O aplicativo utiliza esse auxiliar durante a importação de arquivos.

## Projeto

COIN AREA

Desenvolvimento independente dentro do ecossistema COIN AREA.

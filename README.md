# GameTune

Aplicativo para Windows que analisa o PC, aplica ajustes voltados a jogos em um clique, mede o resultado e desfaz tudo quando você quiser.

> [!WARNING]
> **USE POR SUA CONTA E RISCO.** O GameTune altera configurações do Windows, do driver de vídeo e, se você pedir, o clock da placa de vídeo. Ele é fornecido **sem nenhuma garantia**, e **os autores e colaboradores não se responsabilizam por nenhum problema** decorrente do uso. Leia [Riscos](#riscos) e [Isenção de responsabilidade](#isenção-de-responsabilidade) antes de executar.

![Aba Benchmark do GameTune](docs/benchmark.png)

## O que ele faz

- **Análise:** lê o hardware e o Windows e aponta o que pode melhorar.
- **Ajustes:** três níveis (Mínimo, Médio e Máximo), com cada item explicado. Você escolhe o que entra. Os valores originais são guardados antes de qualquer mudança.
- **Reverter tudo:** devolve os valores originais guardados no backup.
- **Serviços e inicialização:** pausa serviços de outros programas ao otimizar e controla o que abre com o Windows.
- **Benchmark:** mede GPU, CPU, jogo completo, RAM e discos, compara antes e depois com margem de erro e aponta o gargalo. Há também um teste de resistência ao calor.
- **Overclock:** busca o ponto ideal de GPU e VRAM em placas NVIDIA, sem mudar a tensão, e testa a estabilidade de GPU, CPU e RAM.
- **Overlay:** mostra FPS, temperaturas e uso sobre o jogo, sem injetar nada nele.
- **Passeio pela cidade:** a cena do benchmark, só para assistir.

![Cena do passeio pela cidade](docs/cidade.jpg)

O aplicativo não envia dados para fora do PC.

## O que esperar

**O ganho de FPS pode ser pequeno ou nenhum.** Em um PC já bem configurado, a otimização máxima não mudou o FPS médio de forma mensurável no benchmark do próprio GameTune. Vários ajustes tratam de atraso de comandos, engasgos e programas em segundo plano, que o FPS médio não mostra. Meça antes e depois, e reverta se não valer a pena no seu caso.

## Requisitos

- Windows 10 ou 11 de 64 bits (o Windows 10 ainda não foi testado)
- Placa de vídeo compatível com DirectX 11
- Conta de administrador

O aplicativo foi testado em um PC com Windows 11, processador AMD Ryzen e placa NVIDIA. Há suporte no código para processadores Intel e placas AMD e Intel, mas **ele ainda não foi testado nesses equipamentos**. A busca automática de overclock exige placa NVIDIA.

## Como usar

1. Baixe o `GameTune.exe` na página de [Releases](../../releases/latest). Não há instalação.
2. Crie um ponto de restauração do Windows e salve seus trabalhos. O GameTune também tenta criar um ponto antes da primeira otimização, mas isso falha se a Restauração do Sistema estiver desligada.
3. Abra o aplicativo e aceite o pedido de administrador. O executável não tem assinatura digital, então o SmartScreen pode exibir um aviso. Se preferir, compile você mesmo.
4. Em **Benchmark**, rode um teste antes dos ajustes.
5. Em **Ajustes**, confira os itens. No **Painel**, escolha a intensidade e clique em **Otimizar agora**.
6. Reinicie o PC, porque parte dos ajustes só vale depois disso, e repita o mesmo teste.
7. Para desfazer, clique em **Reverter tudo** no Painel e reinicie.

O atalho `Ctrl + Shift + F10` mostra ou esconde o overlay.

**Antes de apagar o GameTune, use Reverter tudo.** Remover o executável não desfaz os ajustes. O backup, as preferências e os resultados ficam em `C:\ProgramData\GameTune`; não apague essa pasta enquanto houver ajustes aplicados.

## Riscos

- **Configurações do Windows:** o aplicativo altera o Registro, serviços, tarefas agendadas, o plano de energia e o perfil do driver NVIDIA. Algum programa ou recurso pode parar de funcionar como você espera.
- **Recursos perdidos:** o nível Máximo desliga itens como widgets, telemetria, SysMain e apps da Microsoft Store em segundo plano.
- **Serviços:** pausar o serviço errado pode afetar backup, sincronização, atualização ou periféricos.
- **Segurança:** o ajuste opcional que desliga a Integridade de memória **reduz a proteção do Windows** contra drivers maliciosos e pode impedir jogos com anti-cheat de abrir. Ele não faz parte de nenhum nível e só é aplicado se você o marcar.
- **Overclock e testes de estabilidade:** podem causar tela piscando, travamento, reinício e perda de trabalho não salvo. Todo overclock traz risco ao hardware e pode afetar a garantia, mesmo sem aumento de tensão.
- **Calor e consumo:** benchmark e testes de estabilidade mantêm o PC em carga máxima. Não use em equipamento com refrigeração deficiente ou fonte instável. Os limites de temperatura dependem de sensores que nem todo PC oferece.
- **Discos:** o teste grava um arquivo temporário de 512 MB em cada disco escolhido.
- **Anti-cheat:** o overlay não injeta código no jogo, mas não há garantia de como cada anti-cheat trata programas desse tipo.
- **Reversão:** pode falhar se o backup for apagado ou danificado, ou se outro programa mudar as mesmas configurações.

Não use em computadores de trabalho, de terceiros ou dos quais você dependa sem ter um backup completo.

## Isenção de responsabilidade

**O GameTune é fornecido "COMO ESTÁ", sem garantia de qualquer tipo, expressa ou implícita.**

**Quem decide usar o programa o faz inteiramente por sua conta e risco.** Na máxima extensão permitida pela lei, os autores, mantenedores e colaboradores **não se responsabilizam em nada** por danos ou problemas causados pelo uso, pelo mau uso ou pela impossibilidade de uso. Isso inclui, entre outros, perda de dados, defeito ou desgaste de hardware, perda de garantia, instabilidade do sistema, falhas de segurança, bloqueio de contas em jogos e lucros cessantes.

Se você não concorda com esses termos, não use o programa. Veja também as seções 15 e 16 da [licença](LICENSE).

## Compilar

É preciso ter o Visual Studio 2022 ou o Build Tools, com as ferramentas de C++ e o SDK do Windows. Não há outras dependências.

```bat
build.bat release
```

O resultado fica em `dist\GameTune.exe`. Também existem `build.bat dev`, que não pede administrador e guarda os dados em uma pasta local, e `build.bat test`, que gera os testes em `build\test\tests.exe`.

## Autoria

O código foi desenvolvido por **Claude**, a inteligência artificial da Anthropic, a pedido e sob a direção do mantenedor deste repositório, que definiu os requisitos e testou o aplicativo. Este não é um produto oficial da Anthropic, que não o endossa nem oferece suporte a ele.

GameTune não tem vínculo com Microsoft, NVIDIA, AMD ou Intel. As marcas citadas pertencem aos seus donos.

## Licença

Copyright (C) 2026 EvandroMassini

Distribuído sob a [GNU Affero General Public License v3.0](LICENSE) (AGPL-3.0). Você pode usar, estudar, modificar e redistribuir o programa. Se distribuir uma versão modificada ou oferecê-la por rede, deve disponibilizar o código-fonte correspondente sob a mesma licença.

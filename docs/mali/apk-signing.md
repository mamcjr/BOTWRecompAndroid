# Assinatura dos APKs da edição Mali

Os APKs experimentais publicados antes desta mudança usavam a chave de debug criada separadamente em cada runner. Verifiquei os APKs ARM64 de `243a091` e `d6ea699`. Ambos usam `com.botwrecomp.android.mali` e `versionCode=56`, mas os certificados SHA-256 são diferentes.

| Build | SHA-256 do certificado |
| --- | --- |
| `243a091` | `1a921f91f3ce5fd05fbe706d29a11b4fac45eb5de58a30bdea999900e0166373` |
| `d6ea699` | `5a22363fce2b4ec4cff72eccd86ad1b0c1cb21cea3b678e05e2c4de759f30078` |

O Android exige o mesmo ID de pacote, uma assinatura compatível e um código de versão igual ou maior para atualizar um app. O APK contém o certificado público. A chave privada usada nos APKs antigos não foi guardada no Actions. [Regras de atualização do Android](https://developer.android.com/google/play/app-updates#how_android_handles_app_updates).

## Migração para o primeiro APK com assinatura permanente

Antes de trocar o APK antigo, abra **Configurações → Saves → Exportar** e guarde o ZIP fora da pasta do app. Faça isso para cada versão do jogo que usa. Instale o primeiro APK permanente após remover o antigo e importe os saves pelo mesmo menu. A reinstalação pode exigir reconfigurar os arquivos do jogo e gerar novamente o código do jogo. Nas próximas atualizações com a chave permanente, instale o APK sobre o anterior.

## Configurar uma vez no repositório

Em um terminal de manutenção, com Java e GitHub CLI autenticado com permissão para configurar o repositório, crie a chave em um diretório privado fora do checkout. Use o mesmo alias e o mesmo arquivo para todas as builds da edição Mali.

```bash
mkdir -p "$HOME/.botwrecompandroid"
chmod 700 "$HOME/.botwrecompandroid"
umask 077
keystore="$HOME/.botwrecompandroid/mali-signing.p12"
keytool -genkeypair -storetype PKCS12 -keystore "$keystore" -alias botw-mali \
  -keyalg RSA -keysize 3072 -validity 10000 -dname 'CN=BOTWRecomp Mali Experimental'
```

Guarde uma cópia protegida do arquivo e da senha. Configure os secrets do Actions com o arquivo em Base64 e a senha informada ao `keytool`. O comando da senha lê o valor interativamente.

```bash
repo=VictorGNW/BOTWRecompAndroid
base64 -w0 "$keystore" | gh secret set BOTW_MALI_KEYSTORE_B64 --repo "$repo"
gh secret set BOTW_MALI_KEYSTORE_PASSWORD --repo "$repo"
set -o pipefail
cert="$(keytool -exportcert -storetype PKCS12 -keystore "$keystore" -alias botw-mali |
  sha256sum | cut -d ' ' -f 1)" &&
  gh variable set BOTW_MALI_SIGNING_SHA256 --repo "$repo" --body "$cert"
```

Reexecute a última build da branch após configurar os três valores. O Gradle continua compilando um APK de debug, e o Actions assina uma cópia com a chave permanente. Antes de publicá-la, verifica o certificado único, o pacote e o código de versão. O artefato passa a incluir `SIGNING-CERT-SHA256`. A chave privada fica nos secrets do Actions e na cópia de segurança do mantenedor.

O código de versão do CI é 56 mais o número da execução do workflow. Uma reexecução conserva seu número. Se o workflow for recriado, preserve um código de versão acima do último publicado. As compilações normais e as compilações locais sem parâmetro de versão mantêm o código anterior.

Os dois APKs históricos foram assinados novamente com um único certificado descartável em um teste local com Android Build Tools 36. As verificações aceitaram ambos e rejeitaram configuração ausente, certificado divergente e código de versão divergente.
